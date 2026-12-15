// SPDX-License-Identifier: Apache-2.0

#include "openmeta/exr_adapter.h"
#include "exr_capture_transfer_internal.h"
#include "metadata_text_fields_internal.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <span>
#include <string_view>

namespace openmeta {
namespace {

    static constexpr uint16_t kExrAttrOpaque = 31U;

    struct ExrTypeCodeMap final {
        std::string_view name;
        uint16_t code = 0;
    };

    static constexpr std::array<ExrTypeCodeMap, 30> kExrTypeCodeMap = {
        ExrTypeCodeMap { "box2i", 1U },
        ExrTypeCodeMap { "box2f", 2U },
        ExrTypeCodeMap { "bytes", 3U },
        ExrTypeCodeMap { "chlist", 4U },
        ExrTypeCodeMap { "chromaticities", 5U },
        ExrTypeCodeMap { "compression", 6U },
        ExrTypeCodeMap { "double", 7U },
        ExrTypeCodeMap { "envmap", 8U },
        ExrTypeCodeMap { "float", 9U },
        ExrTypeCodeMap { "floatvector", 10U },
        ExrTypeCodeMap { "int", 11U },
        ExrTypeCodeMap { "keycode", 12U },
        ExrTypeCodeMap { "lineOrder", 13U },
        ExrTypeCodeMap { "m33f", 14U },
        ExrTypeCodeMap { "m33d", 15U },
        ExrTypeCodeMap { "m44f", 16U },
        ExrTypeCodeMap { "m44d", 17U },
        ExrTypeCodeMap { "preview", 18U },
        ExrTypeCodeMap { "rational", 19U },
        ExrTypeCodeMap { "string", 20U },
        ExrTypeCodeMap { "stringvector", 21U },
        ExrTypeCodeMap { "tiledesc", 22U },
        ExrTypeCodeMap { "timecode", 23U },
        ExrTypeCodeMap { "v2i", 24U },
        ExrTypeCodeMap { "v2f", 25U },
        ExrTypeCodeMap { "v2d", 26U },
        ExrTypeCodeMap { "v3i", 27U },
        ExrTypeCodeMap { "v3f", 28U },
        ExrTypeCodeMap { "v3d", 29U },
        ExrTypeCodeMap { "deepImageState", 30U },
    };

    static std::string_view arena_string(const ByteArena& arena,
                                         ByteSpan span) noexcept
    {
        const std::span<const std::byte> bytes = arena.span(span);
        if (bytes.empty()) {
            return {};
        }
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

    static std::string_view exr_type_name_from_code(uint16_t code) noexcept
    {
        for (size_t i = 0; i < kExrTypeCodeMap.size(); ++i) {
            if (kExrTypeCodeMap[i].code == code) {
                return kExrTypeCodeMap[i].name;
            }
        }
        return {};
    }

    static bool exr_type_uses_raw_bytes(std::string_view type_name) noexcept
    {
        return type_name == "bytes" || type_name == "chlist"
               || type_name == "preview" || type_name == "stringvector";
    }

    static void append_u32le(std::vector<std::byte>* out, uint32_t v) noexcept
    {
        out->push_back(std::byte { static_cast<uint8_t>(v & 0xFFU) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 8) & 0xFFU) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 16) & 0xFFU) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 24) & 0xFFU) });
    }

    static void append_i32le(std::vector<std::byte>* out, int32_t v) noexcept
    {
        append_u32le(out, static_cast<uint32_t>(v));
    }

    static void append_u64le(std::vector<std::byte>* out, uint64_t v) noexcept
    {
        append_u32le(out, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
        append_u32le(out, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFULL));
    }

    static bool read_u64le(std::span<const std::byte> bytes, size_t* off,
                           uint64_t* out) noexcept
    {
        if (!off || !out || *off > bytes.size() || bytes.size() - *off < 8U) {
            return false;
        }
        const size_t i = *off;
        uint64_t v     = 0U;
        for (size_t b = 0; b < 8U; ++b) {
            v |= (static_cast<uint64_t>(
                      static_cast<uint8_t>(bytes[i + b]))
                  << (b * 8U));
        }
        *off += 8U;
        *out = v;
        return true;
    }

    static bool parse_prepared_exr_string_attribute_payload(
        std::span<const std::byte> bytes, std::string* out_name,
        std::vector<std::byte>* out_value) noexcept
    {
        if (!out_name || !out_value) {
            return false;
        }
        size_t off        = 0U;
        uint64_t name_len = 0U;
        if (!read_u64le(bytes, &off, &name_len)
            || name_len > bytes.size() - off) {
            return false;
        }
        const size_t name_size = static_cast<size_t>(name_len);
        out_name->assign(reinterpret_cast<const char*>(bytes.data() + off),
                         name_size);
        off += name_size;

        uint64_t value_len = 0U;
        if (!read_u64le(bytes, &off, &value_len)
            || value_len > bytes.size() - off) {
            return false;
        }
        const size_t value_size = static_cast<size_t>(value_len);
        out_value->assign(bytes.begin() + static_cast<std::ptrdiff_t>(off),
                          bytes.begin()
                              + static_cast<std::ptrdiff_t>(off + value_size));
        off += value_size;
        return off == bytes.size();
    }

    template<typename T>
    static bool value_array_bytes(const ByteArena& arena,
                                  const MetaValue& value,
                                  std::span<const std::byte>* out) noexcept
    {
        if (!out || value.kind != MetaValueKind::Array) {
            return false;
        }
        const std::span<const std::byte> raw = arena.span(value.data.span);
        if (raw.size() != value.count * sizeof(T)) {
            return false;
        }
        *out = raw;
        return true;
    }

    template<typename T>
    static bool append_host_array_i32(const ByteArena& arena,
                                      const MetaValue& value,
                                      std::vector<std::byte>* out) noexcept
    {
        std::span<const std::byte> raw;
        if (!out || !value_array_bytes<T>(arena, value, &raw)) {
            return false;
        }
        out->clear();
        out->reserve(raw.size());
        for (uint32_t i = 0; i < value.count; ++i) {
            T v {};
            std::memcpy(&v, raw.data() + (i * sizeof(T)), sizeof(T));
            append_i32le(out, static_cast<int32_t>(v));
        }
        return true;
    }

    template<typename T>
    static bool append_host_array_u32(const ByteArena& arena,
                                      const MetaValue& value,
                                      std::vector<std::byte>* out) noexcept
    {
        std::span<const std::byte> raw;
        if (!out || !value_array_bytes<T>(arena, value, &raw)) {
            return false;
        }
        out->clear();
        out->reserve(raw.size());
        for (uint32_t i = 0; i < value.count; ++i) {
            T v {};
            std::memcpy(&v, raw.data() + (i * sizeof(T)), sizeof(T));
            append_u32le(out, static_cast<uint32_t>(v));
        }
        return true;
    }

    template<typename T>
    static bool append_host_array_u64(const ByteArena& arena,
                                      const MetaValue& value,
                                      std::vector<std::byte>* out) noexcept
    {
        std::span<const std::byte> raw;
        if (!out || !value_array_bytes<T>(arena, value, &raw)) {
            return false;
        }
        out->clear();
        out->reserve(raw.size());
        for (uint32_t i = 0; i < value.count; ++i) {
            T v {};
            std::memcpy(&v, raw.data() + (i * sizeof(T)), sizeof(T));
            append_u64le(out, static_cast<uint64_t>(v));
        }
        return true;
    }

    static bool infer_scalar_type_name(const MetaValue& value,
                                       std::string_view* out_type) noexcept
    {
        if (!out_type) {
            return false;
        }
        if (value.kind == MetaValueKind::Text) {
            *out_type = "string";
            return true;
        }
        if (value.kind != MetaValueKind::Scalar) {
            return false;
        }
        switch (value.elem_type) {
        case MetaElementType::I32: *out_type = "int"; return true;
        case MetaElementType::F32: *out_type = "float"; return true;
        case MetaElementType::F64: *out_type = "double"; return true;
        case MetaElementType::SRational: *out_type = "rational"; return true;
        default: break;
        }
        return false;
    }

    static bool resolve_exr_type_name(const MetaStore& store,
                                      const Entry& entry,
                                      std::string_view* out_type,
                                      bool* out_is_opaque) noexcept
    {
        if (!out_type || !out_is_opaque) {
            return false;
        }
        *out_is_opaque = false;

        if (entry.origin.wire_type_name.size > 0U) {
            *out_type      = arena_string(store.arena(),
                                          entry.origin.wire_type_name);
            *out_is_opaque = true;
            return !out_type->empty();
        }

        if (entry.origin.wire_type.family == WireFamily::Other
            && entry.origin.wire_type.code != 0U) {
            *out_type = exr_type_name_from_code(entry.origin.wire_type.code);
            if (!out_type->empty()) {
                *out_is_opaque = (entry.origin.wire_type.code
                                  == kExrAttrOpaque);
                return true;
            }
        }

        return infer_scalar_type_name(entry.value, out_type);
    }

    static bool has_nul(std::span<const std::byte> bytes) noexcept
    {
        for (size_t i = 0; i < bytes.size(); ++i) {
            if (bytes[i] == std::byte { 0 }) {
                return true;
            }
        }
        return false;
    }

    enum class ExrCaptureField : uint8_t {
        ExposureTime,
        IsoSpeed,
        CaptureDate,
        UtcOffset,
        Aperture,
        Comments,
        Owner,
        Longitude,
        Latitude,
        Altitude,
        Count,
    };

    static constexpr size_t kExrCaptureFieldCount
        = static_cast<size_t>(ExrCaptureField::Count);

    static constexpr size_t exr_capture_field_index(
        ExrCaptureField field) noexcept
    {
        return static_cast<size_t>(field);
    }

    enum class ExrCaptureConversion : uint8_t {
        Rational,
        Iso,
        Date,
        Offset,
        ImageDescription,
        RightsOwner,
        GpsCoordinate,
        GpsAltitude,
    };

    struct ExrCaptureMapping final {
        ExrCaptureField field;
        std::string_view name;
        std::string_view type_name;
        uint16_t type_code = 0U;
        uint16_t exif_tag = 0U;
        uint16_t exif_type = 0U;
        ExrCaptureConversion conversion = ExrCaptureConversion::Rational;
        std::string_view exif_ifd       = "exififd";
    };

    static constexpr std::array<ExrCaptureMapping, kExrCaptureFieldCount>
        kExrCaptureMappings = { {
            { ExrCaptureField::ExposureTime, "expTime", "float", 9U, 0x829AU,
              5U, ExrCaptureConversion::Rational },
            { ExrCaptureField::IsoSpeed, "isoSpeed", "float", 9U, 0x8827U, 3U,
              ExrCaptureConversion::Iso },
            { ExrCaptureField::CaptureDate, "capDate", "string", 20U, 0x9003U,
              2U, ExrCaptureConversion::Date },
            { ExrCaptureField::UtcOffset, "utcOffset", "float", 9U, 0x9011U, 2U,
              ExrCaptureConversion::Offset },
            { ExrCaptureField::Aperture, "aperture", "float", 9U, 0x829DU, 5U,
              ExrCaptureConversion::Rational },
            { ExrCaptureField::Comments, "comments", "string", 20U, 0x010EU, 2U,
              ExrCaptureConversion::ImageDescription, "ifd0" },
            { ExrCaptureField::Owner,
              "owner",
              "string",
              20U,
              0U,
              0U,
              ExrCaptureConversion::RightsOwner,
              {} },
            { ExrCaptureField::Longitude, "longitude", "float", 9U, 0x0004U, 5U,
              ExrCaptureConversion::GpsCoordinate, "gpsifd" },
            { ExrCaptureField::Latitude, "latitude", "float", 9U, 0x0002U, 5U,
              ExrCaptureConversion::GpsCoordinate, "gpsifd" },
            { ExrCaptureField::Altitude, "altitude", "float", 9U, 0x0006U, 5U,
              ExrCaptureConversion::GpsAltitude, "gpsifd" },
        } };

    struct ExrCaptureCandidate final {
        const Entry* entry = nullptr;
        bool deleted = false;
        bool ambiguous = false;
    };

    struct ExrCapturePlan final {
        MetaValue value;
        BlockId source_block = kInvalidBlockId;
        uint32_t source_order = 0U;
        std::array<char, 19U> text {};
        std::string_view source_text;
        std::array<URational, 3U> coordinate {};
        URational altitude {};
        uint32_t text_size = 0U;
        char gps_reference   = 'N';
        uint8_t altitude_ref = 0U;
        bool ready = false;
    };

    using ExrCaptureCandidates
        = std::array<ExrCaptureCandidate, kExrCaptureFieldCount>;

    struct ExistingExifGpsTags final {
        bool coordinates_present   = false;
        bool altitude_present      = false;
        bool version_present       = false;
        bool version_deleted       = false;
        bool version_valid         = false;
        bool version_ambiguous     = false;
        bool altitude_reference_24 = false;
    };

    struct ExistingExifCaptureTags final {
        std::array<bool, kExrCaptureFieldCount> present {};
        bool date_matches = false;
        bool date_conflicts = false;
    };

    static const ExrCaptureMapping*
    exr_capture_mapping(std::string_view name) noexcept
    {
        for (const ExrCaptureMapping& mapping : kExrCaptureMappings) {
            if (mapping.name == name) {
                return &mapping;
            }
        }
        return nullptr;
    }

    static bool exr_capture_wire_type_matches(
        const ByteArena& arena, const Entry& entry,
        const ExrCaptureMapping& mapping) noexcept
    {
        return entry.origin.wire_type.family == WireFamily::Other
               && entry.origin.wire_type.code == mapping.type_code
               && (entry.origin.wire_type_name.size == 0U
                   || arena_string(arena, entry.origin.wire_type_name)
                          == mapping.type_name);
    }

    static bool same_exr_capture_value(const ByteArena& arena,
                                      const Entry& a, const Entry& b,
                                      const ExrCaptureMapping& mapping) noexcept
    {
        if (a.origin.wire_type.family != b.origin.wire_type.family
            || a.origin.wire_type.code != b.origin.wire_type.code
            || exr_capture_wire_type_matches(arena, a, mapping)
                   != exr_capture_wire_type_matches(arena, b, mapping)
            || a.value.kind != b.value.kind
            || a.value.elem_type != b.value.elem_type
            || a.value.text_encoding != b.value.text_encoding
            || a.value.count != b.value.count) {
            return false;
        }
        if (a.value.kind == MetaValueKind::Text) {
            const std::span<const std::byte> a_bytes
                = arena.span(a.value.data.span);
            const std::span<const std::byte> b_bytes
                = arena.span(b.value.data.span);
            return a_bytes.size() == b_bytes.size()
                   && (a_bytes.empty()
                       || std::memcmp(a_bytes.data(), b_bytes.data(),
                                      a_bytes.size()) == 0);
        }
        if (a.value.kind != MetaValueKind::Scalar
            || a.value.elem_type != MetaElementType::F32
            || a.value.count != 1U) {
            return true;
        }
        return a.value.data.f32_bits == b.value.data.f32_bits;
    }

    static void collect_exr_capture_candidates(
        const MetaStore& source, uint32_t selected_part,
        ExrCaptureCandidates* out)
        noexcept
    {
        if (!out) {
            return;
        }
        *out = {};
        const ByteArena& arena = source.arena();
        for (const Entry& entry : source.entries()) {
            if (entry.key.kind != MetaKeyKind::ExrAttribute
                || entry.key.data.exr_attribute.part_index != selected_part) {
                continue;
            }
            const ExrCaptureMapping* mapping = exr_capture_mapping(
                arena_string(arena, entry.key.data.exr_attribute.name));
            if (!mapping) {
                continue;
            }
            ExrCaptureCandidate& candidate
                = (*out)[exr_capture_field_index(mapping->field)];
            if (any(entry.flags, EntryFlags::Deleted)) {
                candidate.deleted = true;
                continue;
            }
            if (!candidate.entry) {
                candidate.entry = &entry;
            } else if (!same_exr_capture_value(
                           arena, *candidate.entry, entry,
                           *mapping)) {
                candidate.ambiguous = true;
            } else if (entry.origin.block < candidate.entry->origin.block
                       || (entry.origin.block == candidate.entry->origin.block
                           && entry.origin.order_in_block
                                  < candidate.entry->origin.order_in_block)) {
                candidate.entry = &entry;
            }
        }
    }

    static bool exr_f32_to_urational(float value, URational* out) noexcept;

    static bool exr_gps_nonnegative_to_urational(double value,
                                                 URational* out) noexcept
    {
        if (!out || !std::isfinite(value) || value < 0.0) {
            return false;
        }
        if (value == 0.0) {
            *out = { 0U, 1U };
            return true;
        }
        const float as_float = static_cast<float>(value);
        return std::isfinite(as_float) && exr_f32_to_urational(as_float, out);
    }

    static bool exr_gps_coordinate_to_dms(float value, bool latitude,
                                          std::array<URational, 3U>* out,
                                          char* out_reference) noexcept
    {
        if (!out || !out_reference || !std::isfinite(value)) {
            return false;
        }
        const double coordinate = static_cast<double>(value);
        const double maximum    = latitude ? 90.0 : 180.0;
        if (coordinate < -maximum || coordinate > maximum) {
            return false;
        }

        const double magnitude = std::fabs(coordinate);
        uint32_t degrees       = static_cast<uint32_t>(std::floor(magnitude));
        const double minute_value = (magnitude - static_cast<double>(degrees))
                                    * 60.0;
        uint32_t minutes = static_cast<uint32_t>(std::floor(minute_value));
        const double seconds_value
            = (minute_value - static_cast<double>(minutes)) * 60.0;
        URational seconds { 0U, 1U };
        if (!exr_gps_nonnegative_to_urational(seconds_value, &seconds)) {
            return false;
        }
        if (static_cast<uint64_t>(seconds.numer)
            >= static_cast<uint64_t>(seconds.denom) * 60U) {
            seconds = { 0U, 1U };
            ++minutes;
        }
        if (minutes >= 60U) {
            minutes = 0U;
            ++degrees;
        }
        if (degrees > static_cast<uint32_t>(maximum)) {
            return false;
        }

        (*out)[0]           = { degrees, 1U };
        (*out)[1]           = { minutes, 1U };
        (*out)[2]           = seconds;
        const bool negative = std::signbit(value);
        *out_reference      = latitude ? (negative ? 'S' : 'N')
                                       : (negative ? 'W' : 'E');
        return true;
    }

    static ExistingExifGpsTags
    collect_existing_exif_gps_tags(const MetaStore& destination) noexcept
    {
        ExistingExifGpsTags tags;
        const ByteArena& arena = destination.arena();
        bool has_version_value = false;
        std::array<uint8_t, 4U> first_version {};
        for (const Entry& entry : destination.entries()) {
            if (entry.key.kind != MetaKeyKind::ExifTag
                || arena_string(arena, entry.key.data.exif_tag.ifd)
                       != "gpsifd") {
                continue;
            }
            const uint16_t tag = entry.key.data.exif_tag.tag;
            if (tag >= 0x0001U && tag <= 0x0004U) {
                tags.coordinates_present = true;
                continue;
            }
            if (tag == 0x0005U || tag == 0x0006U) {
                tags.altitude_present = true;
                continue;
            }
            if (tag != 0x0000U) {
                continue;
            }
            tags.version_present = true;
            if (any(entry.flags, EntryFlags::Deleted)) {
                tags.version_deleted = true;
                continue;
            }
            if (entry.value.kind != MetaValueKind::Array
                || entry.value.elem_type != MetaElementType::U8
                || entry.value.count != 4U) {
                tags.version_ambiguous = true;
                continue;
            }
            const std::span<const std::byte> bytes = arena.span(
                entry.value.data.span);
            if (bytes.size() != 4U) {
                tags.version_ambiguous = true;
                continue;
            }
            std::array<uint8_t, 4U> version {};
            for (size_t i = 0U; i < version.size(); ++i) {
                version[i] = std::to_integer<uint8_t>(bytes[i]);
            }
            if (has_version_value) {
                tags.version_ambiguous = true;
            } else {
                first_version     = version;
                has_version_value = true;
            }
        }
        if (tags.version_present && !tags.version_deleted
            && !tags.version_ambiguous && has_version_value
            && first_version[0] == 2U && first_version[1] <= 4U
            && first_version[2] == 0U && first_version[3] == 0U) {
            tags.version_valid         = true;
            tags.altitude_reference_24 = first_version[1] >= 4U;
        }
        return tags;
    }

    static bool is_ascii_digit(char value) noexcept
    {
        return value >= '0' && value <= '9';
    }

    static uint32_t read_two_digits(std::string_view text,
                                    size_t offset) noexcept
    {
        return static_cast<uint32_t>(text[offset] - '0') * 10U
               + static_cast<uint32_t>(text[offset + 1U] - '0');
    }

    static bool valid_exr_capture_date(std::string_view text) noexcept
    {
        if (text.size() != 19U || text[4] != ':' || text[7] != ':'
            || text[10] != ' ' || text[13] != ':' || text[16] != ':') {
            return false;
        }
        for (size_t i = 0U; i < text.size(); ++i) {
            if (i != 4U && i != 7U && i != 10U && i != 13U && i != 16U
                && !is_ascii_digit(text[i])) {
                return false;
            }
        }

        const uint32_t year = static_cast<uint32_t>(text[0] - '0') * 1000U
                              + static_cast<uint32_t>(text[1] - '0') * 100U
                              + static_cast<uint32_t>(text[2] - '0') * 10U
                              + static_cast<uint32_t>(text[3] - '0');
        const uint32_t month = read_two_digits(text, 5U);
        const uint32_t day = read_two_digits(text, 8U);
        if (year == 0U || month == 0U || month > 12U
            || read_two_digits(text, 11U) > 23U
            || read_two_digits(text, 14U) > 59U
            || read_two_digits(text, 17U) > 59U) {
            return false;
        }
        static constexpr std::array<uint8_t, 12U> kDaysPerMonth = {
            31U, 28U, 31U, 30U, 31U, 30U,
            31U, 31U, 30U, 31U, 30U, 31U,
        };
        const bool leap = year % 400U == 0U
                          || (year % 4U == 0U && year % 100U != 0U);
        const uint32_t max_day
            = month == 2U && leap ? 29U : kDaysPerMonth[month - 1U];
        return day > 0U && day <= max_day;
    }

    static bool exr_f32_to_urational(float value, URational* out) noexcept
    {
        if (!out || !std::isfinite(value) || value <= 0.0F) {
            return false;
        }
        static constexpr std::array<uint64_t, 10U> denominators = {
            1U, 10U, 100U, 1000U, 10000U, 100000U, 1000000U,
            10000000U, 100000000U, 1000000000U,
        };
        const double exact = static_cast<double>(value);
        const double tolerance = std::max(1.0e-12, std::fabs(exact) * 1.0e-6);
        for (uint64_t denominator : denominators) {
            const double scaled = exact * static_cast<double>(denominator);
            if (!std::isfinite(scaled)
                || scaled > static_cast<double>(UINT32_MAX) + 0.5) {
                continue;
            }
            const double rounded = std::floor(scaled + 0.5);
            if (rounded < 1.0 || rounded > static_cast<double>(UINT32_MAX)) {
                continue;
            }
            uint64_t numerator = static_cast<uint64_t>(rounded);
            uint64_t reduced_denominator = denominator;
            const uint64_t divisor = std::gcd(numerator, reduced_denominator);
            numerator /= divisor;
            reduced_denominator /= divisor;
            const double represented = static_cast<double>(numerator)
                                       / static_cast<double>(reduced_denominator);
            if (std::fabs(represented - exact) <= tolerance) {
                out->numer = static_cast<uint32_t>(numerator);
                out->denom = static_cast<uint32_t>(reduced_denominator);
                return true;
            }
        }
        return false;
    }

    static bool exr_utc_offset_to_exif(float value,
                                      std::array<char, 6U>* out) noexcept
    {
        if (!out || !std::isfinite(value)) {
            return false;
        }
        const double seconds = static_cast<double>(value);
        const double minutes = seconds / 60.0;
        if (std::fabs(seconds) > 14.0 * 3600.0
            || std::trunc(seconds) != seconds || std::trunc(minutes) != minutes) {
            return false;
        }
        const uint32_t magnitude = static_cast<uint32_t>(std::fabs(minutes));
        const uint32_t hours = magnitude / 60U;
        const uint32_t minute = magnitude % 60U;
        (*out)[0] = seconds > 0.0 ? '-' : '+';
        (*out)[1] = static_cast<char>('0' + hours / 10U);
        (*out)[2] = static_cast<char>('0' + hours % 10U);
        (*out)[3] = ':';
        (*out)[4] = static_cast<char>('0' + minute / 10U);
        (*out)[5] = static_cast<char>('0' + minute % 10U);
        return true;
    }

    static bool exr_text_value(const MetaStore& source, const Entry& entry,
                               std::string_view* out_text,
                               bool* out_too_long) noexcept
    {
        if (!out_text || !out_too_long) {
            return false;
        }
        *out_too_long = false;
        if (entry.value.kind != MetaValueKind::Text
            || (entry.value.text_encoding != TextEncoding::Ascii
                && entry.value.text_encoding != TextEncoding::Utf8)) {
            return false;
        }
        const std::span<const std::byte> bytes = source.arena().span(
            entry.value.data.span);
        if (bytes.size() > 65536U) {
            *out_too_long = true;
            return false;
        }
        if (bytes.size() != entry.value.count) {
            return false;
        }
        const std::string_view text
            = bytes.empty() ? std::string_view {}
                            : std::string_view(reinterpret_cast<const char*>(
                                                   bytes.data()),
                                               bytes.size());
        size_t offset = 0U;
        while (offset < text.size()) {
            uint32_t code = 0U;
            if (!detail::capture_utf8_next(text, &offset, &code)
                || !detail::capture_xml_character(code)
                || (entry.value.text_encoding == TextEncoding::Ascii
                    && code >= 128U)) {
                return false;
            }
        }
        *out_text = text;
        return true;
    }

    static void prepare_exr_capture_plan(
        const MetaStore& source, const ExrCaptureCandidate& candidate,
        const ExrCaptureMapping& mapping, ExrCapturePlan* plan,
        ExrCaptureTransferResult* result) noexcept
    {
        if (!plan || !result) {
            return;
        }
        if (candidate.deleted || candidate.ambiguous) {
            result->skipped_ambiguous += 1U;
            return;
        }
        if (!candidate.entry) {
            return;
        }
        const Entry& entry = *candidate.entry;
        if (!exr_capture_wire_type_matches(source.arena(), entry, mapping)) {
            result->skipped_unsupported_type += 1U;
            return;
        }

        if (mapping.conversion == ExrCaptureConversion::Date) {
            if (entry.value.kind != MetaValueKind::Text) {
                result->skipped_invalid_value += 1U;
                return;
            }
            const std::span<const std::byte> bytes
                = source.arena().span(entry.value.data.span);
            const std::string_view date
                = bytes.empty()
                      ? std::string_view {}
                      : std::string_view(
                            reinterpret_cast<const char*>(bytes.data()),
                            bytes.size());
            if (!valid_exr_capture_date(date)) {
                result->skipped_invalid_value += 1U;
                return;
            }
            std::memcpy(plan->text.data(), date.data(), date.size());
            plan->text_size = static_cast<uint32_t>(date.size());
        } else if (mapping.conversion == ExrCaptureConversion::ImageDescription
                   || mapping.conversion == ExrCaptureConversion::RightsOwner) {
            bool too_long = false;
            if (!exr_text_value(source, entry, &plan->source_text, &too_long)) {
                if (too_long) {
                    result->skipped_unrepresentable += 1U;
                } else {
                    result->skipped_invalid_value += 1U;
                }
                return;
            }
            if (mapping.conversion == ExrCaptureConversion::RightsOwner
                && plan->source_text.empty()) {
                result->skipped_invalid_value += 1U;
                return;
            }
        } else {
            if (entry.value.kind != MetaValueKind::Scalar
                || entry.value.elem_type != MetaElementType::F32
                || entry.value.count != 1U) {
                result->skipped_invalid_value += 1U;
                return;
            }
            const float value = std::bit_cast<float>(entry.value.data.f32_bits);
            if (!std::isfinite(value)) {
                result->skipped_invalid_value += 1U;
                return;
            }
            switch (mapping.conversion) {
            case ExrCaptureConversion::Rational: {
                if (value <= 0.0F) {
                    result->skipped_invalid_value += 1U;
                    return;
                }
                URational rational;
                if (!exr_f32_to_urational(value, &rational)) {
                    result->skipped_unrepresentable += 1U;
                    return;
                }
                plan->value = make_urational(rational.numer, rational.denom);
                break;
            }
            case ExrCaptureConversion::Iso:
                if (value <= 0.0F) {
                    result->skipped_invalid_value += 1U;
                    return;
                }
                if (value > static_cast<float>(UINT16_MAX)
                    || std::trunc(value) != value) {
                    result->skipped_unrepresentable += 1U;
                    return;
                }
                plan->value = make_u16(static_cast<uint16_t>(value));
                break;
            case ExrCaptureConversion::Offset: {
                std::array<char, 6U> offset {};
                if (!exr_utc_offset_to_exif(value, &offset)) {
                    result->skipped_unrepresentable += 1U;
                    return;
                }
                std::memcpy(plan->text.data(), offset.data(), offset.size());
                plan->text_size = static_cast<uint32_t>(offset.size());
                break;
            }
            case ExrCaptureConversion::Date: return;
            case ExrCaptureConversion::GpsCoordinate: {
                const bool latitude = mapping.field
                                      == ExrCaptureField::Latitude;
                if (!exr_gps_coordinate_to_dms(value, latitude,
                                               &plan->coordinate,
                                               &plan->gps_reference)) {
                    const double maximum = latitude ? 90.0 : 180.0;
                    if (static_cast<double>(value) < -maximum
                        || static_cast<double>(value) > maximum) {
                        result->skipped_invalid_value += 1U;
                    } else {
                        result->skipped_unrepresentable += 1U;
                    }
                    return;
                }
                break;
            }
            case ExrCaptureConversion::GpsAltitude: {
                const double altitude = std::fabs(static_cast<double>(value));
                if (!exr_gps_nonnegative_to_urational(altitude,
                                                      &plan->altitude)) {
                    result->skipped_unrepresentable += 1U;
                    return;
                }
                plan->altitude_ref = std::signbit(value) ? 1U : 0U;
                plan->value        = make_urational(plan->altitude.numer,
                                                    plan->altitude.denom);
                break;
            }
            case ExrCaptureConversion::ImageDescription:
            case ExrCaptureConversion::RightsOwner: return;
            }
        }
        plan->source_block = entry.origin.block;
        plan->source_order = entry.origin.order_in_block;
        plan->ready = true;
    }

    static bool exif_text_matches(const ByteArena& arena, const Entry& entry,
                                  std::string_view text) noexcept
    {
        if (entry.value.kind != MetaValueKind::Text) {
            return false;
        }
        const std::span<const std::byte> value
            = arena.span(entry.value.data.span);
        return value.size() == text.size()
               && (value.empty()
                   || std::memcmp(value.data(), text.data(), value.size()) == 0);
    }

    static ExistingExifCaptureTags collect_existing_exif_capture_tags(
        const MetaStore& destination, std::string_view source_date) noexcept
    {
        ExistingExifCaptureTags tags;
        const ByteArena& arena = destination.arena();
        for (const Entry& entry : destination.entries()) {
            if (entry.key.kind != MetaKeyKind::ExifTag) {
                continue;
            }
            const std::string_view ifd
                = arena_string(arena, entry.key.data.exif_tag.ifd);
            const ExrCaptureMapping* mapping = nullptr;
            for (const ExrCaptureMapping& candidate : kExrCaptureMappings) {
                if (candidate.exif_tag != 0U
                    && candidate.exif_tag == entry.key.data.exif_tag.tag
                    && candidate.exif_ifd == ifd
                    && candidate.conversion
                           != ExrCaptureConversion::GpsCoordinate
                    && candidate.conversion
                           != ExrCaptureConversion::GpsAltitude) {
                    mapping = &candidate;
                    break;
                }
            }
            if (!mapping) {
                continue;
            }
            const size_t index = exr_capture_field_index(mapping->field);
            tags.present[index] = true;
            if (mapping->conversion != ExrCaptureConversion::Date) {
                continue;
            }
            if (any(entry.flags, EntryFlags::Deleted)
                || source_date.empty()
                || !exif_text_matches(arena, entry, source_date)) {
                tags.date_conflicts = true;
            } else {
                tags.date_matches = true;
            }
        }
        return tags;
    }

    static bool
    existing_xmp_rights_owner_present(const MetaStore& destination) noexcept
    {
        static constexpr std::string_view kXmpRightsNamespace
            = "http://ns.adobe.com/xap/1.0/rights/";
        const ByteArena& arena = destination.arena();
        for (const Entry& entry : destination.entries()) {
            if (entry.key.kind != MetaKeyKind::XmpProperty) {
                continue;
            }
            const std::string_view name_space
                = arena_string(arena, entry.key.data.xmp_property.schema_ns);
            const std::string_view path
                = arena_string(arena,
                               entry.key.data.xmp_property.property_path);
            if (name_space == kXmpRightsNamespace
                && (path == "Owner" || path.starts_with("Owner["))) {
                return true;
            }
        }
        return false;
    }

    static void suppress_existing_exif_fields(
        std::array<ExrCapturePlan, kExrCaptureFieldCount>* plans,
        const ExistingExifCaptureTags& existing,
        ExrCaptureTransferResult* result) noexcept
    {
        const size_t date_index
            = exr_capture_field_index(ExrCaptureField::CaptureDate);
        const size_t offset_index
            = exr_capture_field_index(ExrCaptureField::UtcOffset);
        const bool source_date_ready = (*plans)[date_index].ready;
        bool date_agrees = source_date_ready;
        if (source_date_ready && existing.present[date_index]) {
            (*plans)[date_index].ready = false;
            result->preserved_existing += 1U;
            date_agrees = existing.date_matches && !existing.date_conflicts;
        }
        if ((*plans)[offset_index].ready && !date_agrees) {
            (*plans)[offset_index].ready = false;
            if (source_date_ready && existing.present[date_index]) {
                result->skipped_ambiguous += 1U;
            } else {
                result->skipped_invalid_value += 1U;
            }
        }
        for (size_t i = 0U; i < kExrCaptureMappings.size(); ++i) {
            const size_t index = exr_capture_field_index(
                kExrCaptureMappings[i].field);
            if (index != date_index && (*plans)[index].ready
                && existing.present[index]) {
                (*plans)[index].ready = false;
                result->preserved_existing += 1U;
            }
        }
    }

    using ExrCapturePlans
        = std::array<ExrCapturePlan, kExrCaptureFieldCount>;

    static bool append_exr_capture_exif_entry(
        MetaStore* destination, const ExrCaptureMapping& mapping,
        const ExrCapturePlan& plan) noexcept
    {
        if (!destination) {
            return false;
        }
        Entry entry;
        entry.key = make_exif_tag_key(destination->arena(), mapping.exif_ifd,
                                      mapping.exif_tag);
        if (mapping.conversion == ExrCaptureConversion::ImageDescription) {
            entry.value = make_text(destination->arena(), plan.source_text,
                                    TextEncoding::Utf8);
        } else if (plan.text_size > 0U) {
            entry.value
                = make_text(destination->arena(),
                            std::string_view(plan.text.data(), plan.text_size),
                            TextEncoding::Ascii);
        } else {
            entry.value = plan.value;
        }
        if (destination->arena().limit_exceeded()) {
            return false;
        }
        entry.origin.block = plan.source_block;
        entry.origin.order_in_block = plan.source_order;
        entry.origin.wire_type.family = WireFamily::Tiff;
        entry.origin.wire_type.code = mapping.exif_type;
        const uint32_t text_size
            = mapping.conversion == ExrCaptureConversion::ImageDescription
                  ? static_cast<uint32_t>(plan.source_text.size())
                  : plan.text_size;
        entry.origin.wire_count = mapping.exif_type == 2U ? text_size + 1U : 1U;
        entry.flags = EntryFlags::Derived;
        return destination->add_entry(entry) != kInvalidEntryId
               && !destination->arena().limit_exceeded();
    }

    static bool append_exr_owner_xmp_entry(MetaStore* destination,
                                           const ExrCapturePlan& plan) noexcept
    {
        static constexpr std::string_view kXmpRightsNamespace
            = "http://ns.adobe.com/xap/1.0/rights/";
        if (!destination || destination->is_finalized()) {
            return false;
        }
        Entry entry;
        entry.key   = make_xmp_property_key(destination->arena(),
                                            kXmpRightsNamespace, "Owner[1]");
        entry.value = make_text(destination->arena(), plan.source_text,
                                TextEncoding::Utf8);
        if (destination->arena().limit_exceeded()) {
            return false;
        }
        entry.origin.block          = plan.source_block;
        entry.origin.order_in_block = plan.source_order;
        entry.flags                 = EntryFlags::Derived;
        return destination->add_entry(entry) != kInvalidEntryId
               && !destination->arena().limit_exceeded();
    }

    static bool append_exr_gps_entry(MetaStore* destination, uint16_t tag,
                                     uint16_t type, uint32_t count,
                                     const MetaValue& value,
                                     BlockId source_block,
                                     uint32_t source_order) noexcept
    {
        if (!destination) {
            return false;
        }
        Entry entry;
        entry.key   = make_exif_tag_key(destination->arena(), "gpsifd", tag);
        entry.value = value;
        if (destination->arena().limit_exceeded()) {
            return false;
        }
        entry.origin.block            = source_block;
        entry.origin.order_in_block   = source_order;
        entry.origin.wire_type.family = WireFamily::Tiff;
        entry.origin.wire_type.code   = type;
        entry.origin.wire_count       = count;
        entry.flags                   = EntryFlags::Derived;
        return destination->add_entry(entry) != kInvalidEntryId
               && !destination->arena().limit_exceeded();
    }

    static bool append_exr_gps_coordinate(MetaStore* destination,
                                          uint16_t coordinate_tag,
                                          uint16_t reference_tag,
                                          const ExrCapturePlan& plan) noexcept
    {
        const char reference = plan.gps_reference;
        const MetaValue reference_value
            = make_text(destination->arena(), std::string_view(&reference, 1U),
                        TextEncoding::Ascii);
        if (destination->arena().limit_exceeded()
            || !append_exr_gps_entry(destination, reference_tag, 2U, 2U,
                                     reference_value, plan.source_block,
                                     plan.source_order)) {
            return false;
        }
        const MetaValue coordinate = make_urational_array(destination->arena(),
                                                          plan.coordinate);
        return !destination->arena().limit_exceeded()
               && append_exr_gps_entry(destination, coordinate_tag, 5U, 3U,
                                       coordinate, plan.source_block,
                                       plan.source_order);
    }

    static bool append_exr_gps_altitude(MetaStore* destination,
                                        const ExrCapturePlan& plan,
                                        bool altitude_reference_24) noexcept
    {
        const uint8_t reference = altitude_reference_24
                                      ? static_cast<uint8_t>(
                                            plan.altitude_ref == 0U ? 2U : 3U)
                                      : plan.altitude_ref;
        if (!append_exr_gps_entry(destination, 0x0005U, 1U, 1U,
                                  make_u8(reference), plan.source_block,
                                  plan.source_order)) {
            return false;
        }
        return append_exr_gps_entry(destination, 0x0006U, 5U, 1U,
                                    make_urational(plan.altitude.numer,
                                                   plan.altitude.denom),
                                    plan.source_block, plan.source_order);
    }

    static bool append_exr_gps_version(MetaStore* destination,
                                       const ExrCapturePlan& plan) noexcept
    {
        static constexpr std::array<uint8_t, 4U> kGpsVersion = { 2U, 3U, 0U,
                                                                 0U };
        return append_exr_gps_entry(destination, 0x0000U, 1U, 4U,
                                    make_u8_array(destination->arena(),
                                                  kGpsVersion),
                                    plan.source_block, plan.source_order);
    }

    static bool encode_exr_attribute_value(const MetaStore& store,
                                           const Entry& entry,
                                           std::string_view type_name,
                                           bool is_opaque,
                                           std::vector<std::byte>* out) noexcept
    {
        if (!out) {
            return false;
        }

        const ByteArena& arena = store.arena();
        const MetaValue& value = entry.value;

        if ((is_opaque || exr_type_uses_raw_bytes(type_name))
            && value.kind == MetaValueKind::Bytes) {
            const std::span<const std::byte> raw = arena.span(value.data.span);
            out->assign(raw.begin(), raw.end());
            return true;
        }

        if (type_name == "string" && value.kind == MetaValueKind::Text) {
            const std::span<const std::byte> raw = arena.span(value.data.span);
            if (has_nul(raw)) {
                return false;
            }
            out->assign(raw.begin(), raw.end());
            return true;
        }

        if (type_name == "int" && value.kind == MetaValueKind::Scalar
            && value.elem_type == MetaElementType::I32) {
            out->clear();
            out->reserve(4U);
            append_i32le(out, static_cast<int32_t>(value.data.i64));
            return true;
        }

        if (type_name == "float" && value.kind == MetaValueKind::Scalar
            && value.elem_type == MetaElementType::F32) {
            out->clear();
            out->reserve(4U);
            append_u32le(out, value.data.f32_bits);
            return true;
        }

        if (type_name == "double" && value.kind == MetaValueKind::Scalar
            && value.elem_type == MetaElementType::F64) {
            out->clear();
            out->reserve(8U);
            append_u64le(out, value.data.f64_bits);
            return true;
        }

        if ((type_name == "compression" || type_name == "envmap"
             || type_name == "lineOrder" || type_name == "deepImageState")
            && value.kind == MetaValueKind::Scalar
            && value.elem_type == MetaElementType::U8) {
            out->assign(1U, std::byte { static_cast<uint8_t>(value.data.u64) });
            return true;
        }

        if (type_name == "rational" && value.kind == MetaValueKind::Scalar
            && value.elem_type == MetaElementType::SRational
            && value.data.sr.denom >= 0) {
            out->clear();
            out->reserve(8U);
            append_i32le(out, value.data.sr.numer);
            append_u32le(out, static_cast<uint32_t>(value.data.sr.denom));
            return true;
        }

        if (type_name == "floatvector"
            && value.elem_type == MetaElementType::F32) {
            return append_host_array_u32<uint32_t>(arena, value, out);
        }

        if (type_name == "box2i" && value.elem_type == MetaElementType::I32
            && value.count == 4U) {
            return append_host_array_i32<int32_t>(arena, value, out);
        }

        if ((type_name == "box2f" && value.count == 4U)
            || (type_name == "v2f" && value.count == 2U)
            || (type_name == "v3f" && value.count == 3U)
            || (type_name == "m33f" && value.count == 9U)
            || (type_name == "m44f" && value.count == 16U)
            || (type_name == "chromaticities" && value.count == 8U)) {
            if (value.elem_type != MetaElementType::F32) {
                return false;
            }
            return append_host_array_u32<uint32_t>(arena, value, out);
        }

        if ((type_name == "v2i" && value.count == 2U)
            || (type_name == "v3i" && value.count == 3U)
            || (type_name == "keycode" && value.count == 7U)) {
            if (value.elem_type != MetaElementType::I32) {
                return false;
            }
            return append_host_array_i32<int32_t>(arena, value, out);
        }

        if (type_name == "timecode" && value.count == 2U) {
            if (value.elem_type != MetaElementType::U32) {
                return false;
            }
            return append_host_array_u32<uint32_t>(arena, value, out);
        }

        if ((type_name == "v2d" && value.count == 2U)
            || (type_name == "v3d" && value.count == 3U)
            || (type_name == "m33d" && value.count == 9U)
            || (type_name == "m44d" && value.count == 16U)) {
            if (value.elem_type != MetaElementType::F64) {
                return false;
            }
            return append_host_array_u64<uint64_t>(arena, value, out);
        }

        if (type_name == "tiledesc" && value.kind == MetaValueKind::Array
            && value.elem_type == MetaElementType::U32 && value.count == 3U) {
            std::span<const std::byte> raw;
            if (!value_array_bytes<uint32_t>(arena, value, &raw)) {
                return false;
            }
            uint32_t v[3] = {};
            for (uint32_t i = 0; i < 3U; ++i) {
                std::memcpy(&v[i], raw.data() + (i * sizeof(uint32_t)),
                            sizeof(uint32_t));
            }
            if (v[2] > 255U) {
                return false;
            }
            out->clear();
            out->reserve(9U);
            append_u32le(out, v[0]);
            append_u32le(out, v[1]);
            out->push_back(std::byte { static_cast<uint8_t>(v[2]) });
            return true;
        }

        return false;
    }

    static bool exr_attribute_part_less(const ExrAdapterAttribute& a,
                                        const ExrAdapterAttribute& b) noexcept
    {
        return a.part_index < b.part_index;
    }

}  // namespace


ExrAdapterResult
build_exr_attribute_batch(const MetaStore& store, ExrAdapterBatch* out,
                          const ExrAdapterOptions& options) noexcept
{
    ExrAdapterResult result;
    if (!out) {
        result.status  = ExrAdapterStatus::InvalidArgument;
        result.errors  = 1U;
        result.message = "out is null";
        return result;
    }

    ExrAdapterBatch batch;
    batch.encoding_version = kExrCanonicalEncodingVersion;
    batch.options          = options;

    const std::span<const Entry> entries = store.entries();
    for (size_t i = 0; i < entries.size(); ++i) {
        const Entry& entry = entries[i];
        if (entry.key.kind != MetaKeyKind::ExrAttribute) {
            continue;
        }

        std::string_view type_name;
        bool is_opaque = false;
        if (!resolve_exr_type_name(store, entry, &type_name, &is_opaque)) {
            result.failed_entry = static_cast<EntryId>(i);
            result.errors += 1U;
            result.message = "unable to resolve EXR type name";
            if (options.fail_on_unencodable) {
                result.status = ExrAdapterStatus::Unsupported;
                return result;
            }
            result.skipped += 1U;
            continue;
        }

        if (is_opaque && !options.include_opaque) {
            result.skipped += 1U;
            continue;
        }

        ExrAdapterAttribute attr;
        attr.part_index = entry.key.data.exr_attribute.part_index;
        attr.name.assign(
            arena_string(store.arena(), entry.key.data.exr_attribute.name));
        attr.type_name.assign(type_name.data(), type_name.size());
        attr.is_opaque = is_opaque;
        if (!encode_exr_attribute_value(store, entry, type_name, is_opaque,
                                        &attr.value)) {
            result.failed_entry = static_cast<EntryId>(i);
            result.errors += 1U;
            result.message = "unable to encode EXR attribute value";
            if (options.fail_on_unencodable) {
                result.status = ExrAdapterStatus::Unsupported;
                return result;
            }
            result.skipped += 1U;
            continue;
        }

        batch.attributes.push_back(std::move(attr));
        result.exported += 1U;
    }

    std::stable_sort(batch.attributes.begin(), batch.attributes.end(),
                     exr_attribute_part_less);

    *out          = std::move(batch);
    result.status = ExrAdapterStatus::Ok;
    return result;
}

ExrAdapterResult
build_prepared_exr_attribute_batch(const PreparedTransferBundle& bundle,
                                   ExrAdapterBatch* out,
                                   const ExrAdapterOptions& options) noexcept
{
    ExrAdapterResult result;
    if (!out) {
        result.status  = ExrAdapterStatus::InvalidArgument;
        result.errors  = 1U;
        result.message = "out batch is null";
        return result;
    }

    out->encoding_version = kExrCanonicalEncodingVersion;
    out->options          = options;
    out->attributes.clear();

    if (bundle.target_format != TransferTargetFormat::Exr) {
        result.status  = ExrAdapterStatus::Unsupported;
        result.errors  = 1U;
        result.message = "prepared bundle target format is not exr";
        return result;
    }

    out->attributes.reserve(bundle.blocks.size());
    for (size_t i = 0; i < bundle.blocks.size(); ++i) {
        const PreparedTransferBlock& block = bundle.blocks[i];
        if (block.kind != TransferBlockKind::ExrAttribute
            || block.route != "exr:attribute-string") {
            result.status  = ExrAdapterStatus::Unsupported;
            result.errors  = 1U;
            result.message = "prepared bundle contains unsupported exr block";
            return result;
        }

        std::string name;
        std::vector<std::byte> value;
        if (!parse_prepared_exr_string_attribute_payload(
                std::span<const std::byte>(block.payload.data(),
                                           block.payload.size()),
                &name, &value)) {
            result.status  = ExrAdapterStatus::Unsupported;
            result.errors  = 1U;
            result.message = "prepared exr attribute payload is malformed";
            return result;
        }

        ExrAdapterAttribute attr;
        attr.part_index = 0U;
        attr.name       = std::move(name);
        attr.type_name  = "string";
        attr.value      = std::move(value);
        attr.is_opaque  = false;
        out->attributes.push_back(std::move(attr));
    }

    result.status   = ExrAdapterStatus::Ok;
    result.exported = static_cast<uint32_t>(out->attributes.size());
    return result;
}


BuildExrAttributeBatchFileResult
build_exr_attribute_batch_from_file(
    const char* path, ExrAdapterBatch* out,
    const BuildExrAttributeBatchFileOptions& options) noexcept
{
    BuildExrAttributeBatchFileResult result;

    PrepareTransferFileOptions prepare_options = options.prepare;
    prepare_options.prepare.target_format      = TransferTargetFormat::Exr;
    result.prepared = prepare_metadata_for_target_file(path, prepare_options);
    if (result.prepared.file_status != TransferFileStatus::Ok
        || result.prepared.prepare.status != TransferStatus::Ok) {
        if (result.prepared.prepare.status == TransferStatus::InvalidArgument) {
            result.adapter.status = ExrAdapterStatus::InvalidArgument;
        } else {
            result.adapter.status = ExrAdapterStatus::Unsupported;
        }
        result.adapter.errors = 1U;
        result.adapter.message = result.prepared.prepare.message;
        return result;
    }

    result.adapter = build_prepared_exr_attribute_batch(result.prepared.bundle,
                                                        out,
                                                        options.adapter);
    return result;
}


ExrAdapterStatus
build_exr_attribute_part_spans(const ExrAdapterBatch& batch,
                               std::vector<ExrAdapterPartSpan>* out) noexcept
{
    if (!out) {
        return ExrAdapterStatus::InvalidArgument;
    }

    out->clear();
    const std::span<const ExrAdapterAttribute> attrs(batch.attributes.data(),
                                                     batch.attributes.size());
    if (attrs.empty()) {
        return ExrAdapterStatus::Ok;
    }

    out->reserve(attrs.size());
    uint32_t first = 0U;
    while (first < attrs.size()) {
        const uint32_t part_index = attrs[first].part_index;
        uint32_t last             = first + 1U;
        while (last < attrs.size()) {
            if (attrs[last].part_index < part_index) {
                out->clear();
                return ExrAdapterStatus::Unsupported;
            }
            if (attrs[last].part_index != part_index) {
                break;
            }
            last += 1U;
        }
        ExrAdapterPartSpan span;
        span.part_index      = part_index;
        span.first_attribute = first;
        span.attribute_count = last - first;
        out->push_back(span);
        first = last;
    }

    return ExrAdapterStatus::Ok;
}


ExrAdapterStatus
build_exr_attribute_part_views(const ExrAdapterBatch& batch,
                               std::vector<ExrAdapterPartView>* out) noexcept
{
    if (!out) {
        return ExrAdapterStatus::InvalidArgument;
    }

    std::vector<ExrAdapterPartSpan> spans;
    const ExrAdapterStatus status = build_exr_attribute_part_spans(batch,
                                                                   &spans);
    if (status != ExrAdapterStatus::Ok) {
        out->clear();
        return status;
    }

    out->clear();
    out->reserve(spans.size());
    const std::span<const ExrAdapterAttribute> attrs(batch.attributes.data(),
                                                     batch.attributes.size());
    for (size_t i = 0; i < spans.size(); ++i) {
        ExrAdapterPartView view;
        view.part_index = spans[i].part_index;
        view.attributes = attrs.subspan(spans[i].first_attribute,
                                        spans[i].attribute_count);
        out->push_back(view);
    }
    return ExrAdapterStatus::Ok;
}


ExrAdapterReplayResult
replay_exr_attribute_batch(const ExrAdapterBatch& batch,
                           const ExrAdapterReplayCallbacks& callbacks) noexcept
{
    ExrAdapterReplayResult result;
    if (!callbacks.emit_attribute) {
        result.status  = ExrAdapterStatus::InvalidArgument;
        result.message = "emit_attribute callback is null";
        return result;
    }

    std::vector<ExrAdapterPartSpan> spans;
    const ExrAdapterStatus span_status = build_exr_attribute_part_spans(batch,
                                                                        &spans);
    if (span_status != ExrAdapterStatus::Ok) {
        result.status  = span_status;
        result.message = "attribute batch is not grouped by part";
        return result;
    }

    const std::span<const ExrAdapterAttribute> attrs(batch.attributes.data(),
                                                     batch.attributes.size());
    for (size_t i = 0; i < spans.size(); ++i) {
        const ExrAdapterPartSpan& span = spans[i];
        if (callbacks.begin_part) {
            const ExrAdapterStatus status
                = callbacks.begin_part(callbacks.user, span.part_index,
                                       span.attribute_count);
            if (status != ExrAdapterStatus::Ok) {
                result.status            = status;
                result.failed_part_index = span.part_index;
                result.message           = "begin_part callback failed";
                return result;
            }
        }

        for (uint32_t j = 0; j < span.attribute_count; ++j) {
            const uint32_t attr_index = span.first_attribute + j;
            const ExrAdapterStatus status
                = callbacks.emit_attribute(callbacks.user, span.part_index,
                                           &attrs[attr_index]);
            if (status != ExrAdapterStatus::Ok) {
                result.status                 = status;
                result.failed_part_index      = span.part_index;
                result.failed_attribute_index = attr_index;
                result.message = "emit_attribute callback failed";
                return result;
            }
            result.replayed_attributes += 1U;
        }

        if (callbacks.end_part) {
            const ExrAdapterStatus status = callbacks.end_part(callbacks.user,
                                                               span.part_index);
            if (status != ExrAdapterStatus::Ok) {
                result.status            = status;
                result.failed_part_index = span.part_index;
                result.message           = "end_part callback failed";
                return result;
            }
        }

        result.replayed_parts += 1U;
    }

    result.status = ExrAdapterStatus::Ok;
    return result;
}


ExrCaptureTransferResult
append_exr_capture_metadata(const MetaStore& source, uint32_t selected_part,
                            MetaStore* destination, bool omit_gps,
                            bool omit_owner) noexcept
{
    ExrCaptureTransferResult result;
    // Text plans borrow source storage until the last property is appended.
    if (!destination || destination == &source || destination->is_finalized()) {
        result.append_ok = false;
        return result;
    }

    ExrCaptureCandidates candidates {};
    collect_exr_capture_candidates(source, selected_part, &candidates);

    ExrCapturePlans plans {};
    for (const ExrCaptureMapping& mapping : kExrCaptureMappings) {
        const size_t index = exr_capture_field_index(mapping.field);
        const ExrCaptureCandidate& candidate = candidates[index];
        ExrCapturePlan& plan = plans[index];
        const bool gps
            = mapping.conversion == ExrCaptureConversion::GpsCoordinate
              || mapping.conversion == ExrCaptureConversion::GpsAltitude;
        if ((omit_gps && gps)
            || (omit_owner
                && mapping.conversion == ExrCaptureConversion::RightsOwner)) {
            continue;
        }
        prepare_exr_capture_plan(source, candidate, mapping, &plan, &result);
    }

    const size_t longitude_index = exr_capture_field_index(
        ExrCaptureField::Longitude);
    const size_t latitude_index = exr_capture_field_index(
        ExrCaptureField::Latitude);
    const size_t altitude_index = exr_capture_field_index(
        ExrCaptureField::Altitude);
    const ExrCaptureCandidate& longitude_candidate = candidates[longitude_index];
    const ExrCaptureCandidate& latitude_candidate = candidates[latitude_index];
    const bool source_coordinates_present         = longitude_candidate.entry
                                            || longitude_candidate.deleted
                                            || latitude_candidate.entry
                                            || latitude_candidate.deleted;
    bool coordinates_ready = plans[longitude_index].ready
                             && plans[latitude_index].ready;
    if (source_coordinates_present && !coordinates_ready
        && (!(longitude_candidate.entry || longitude_candidate.deleted)
            || !(latitude_candidate.entry || latitude_candidate.deleted))) {
        ++result.skipped_ambiguous;
    }
    bool altitude_ready = plans[altitude_index].ready;

    const ExistingExifGpsTags existing_gps = collect_existing_exif_gps_tags(
        *destination);
    if ((existing_gps.version_present
         && (!existing_gps.version_valid || existing_gps.version_deleted
             || existing_gps.version_ambiguous))
        && (coordinates_ready || altitude_ready)) {
        coordinates_ready = false;
        altitude_ready    = false;
        ++result.skipped_ambiguous;
    }
    if (coordinates_ready && existing_gps.coordinates_present) {
        coordinates_ready = false;
        ++result.preserved_existing;
    }
    if (altitude_ready && existing_gps.altitude_present) {
        altitude_ready = false;
        ++result.preserved_existing;
    }

    const ExrCapturePlan& date_plan
        = plans[exr_capture_field_index(ExrCaptureField::CaptureDate)];
    const std::string_view source_date
        = date_plan.ready
              ? std::string_view(date_plan.text.data(), date_plan.text_size)
              : std::string_view {};
    const ExistingExifCaptureTags existing
        = collect_existing_exif_capture_tags(*destination, source_date);
    suppress_existing_exif_fields(&plans, existing, &result);

    const size_t owner_index = exr_capture_field_index(ExrCaptureField::Owner);
    if (plans[owner_index].ready
        && existing_xmp_rights_owner_present(*destination)) {
        plans[owner_index].ready = false;
        ++result.preserved_existing;
    }

    for (const ExrCaptureMapping& mapping : kExrCaptureMappings) {
        const ExrCapturePlan& plan
            = plans[exr_capture_field_index(mapping.field)];
        if (!plan.ready
            || mapping.conversion == ExrCaptureConversion::GpsCoordinate
            || mapping.conversion == ExrCaptureConversion::GpsAltitude) {
            continue;
        }
        const bool appended
            = mapping.conversion == ExrCaptureConversion::RightsOwner
                  ? append_exr_owner_xmp_entry(destination, plan)
                  : append_exr_capture_exif_entry(destination, mapping, plan);
        if (!appended) {
            result.append_ok = false;
            return result;
        }
        ++result.entries_added;
    }

    const ExrCapturePlan* gps_version_source = nullptr;
    if (coordinates_ready) {
        gps_version_source = &plans[latitude_index];
        if (!append_exr_gps_coordinate(destination, 0x0002U, 0x0001U,
                                       plans[latitude_index])
            || !append_exr_gps_coordinate(destination, 0x0004U, 0x0003U,
                                          plans[longitude_index])) {
            result.append_ok = false;
            return result;
        }
        result.entries_added += 4U;
    }
    if (altitude_ready) {
        if (!gps_version_source) {
            gps_version_source = &plans[altitude_index];
        }
        if (!append_exr_gps_altitude(destination, plans[altitude_index],
                                     existing_gps.altitude_reference_24)) {
            result.append_ok = false;
            return result;
        }
        result.entries_added += 2U;
    }
    if (gps_version_source && !existing_gps.version_present) {
        if (!append_exr_gps_version(destination, *gps_version_source)) {
            result.append_ok = false;
            return result;
        }
        ++result.entries_added;
    }
    return result;
}

}  // namespace openmeta
