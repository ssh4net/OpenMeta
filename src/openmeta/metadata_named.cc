// SPDX-License-Identifier: Apache-2.0

#include "openmeta/metadata_named.h"

#include "metadata_capture_fields_internal.h"
#include "metadata_gps_fields_internal.h"
#include "metadata_logical_field_internal.h"
#include "metadata_ratio_internal.h"
#include "metadata_translation_iptc_xmp_mapping_internal.h"
#include "xmp_datetime_internal.h"
#include "xmp_structure_internal.h"

#include <array>
#include <charconv>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace openmeta {
namespace {

    using Status = MetadataNamedStatus;
    using Choice = MetadataNamedChoice;
    using detail::capture::ExactRatio;
    using detail::capture::NumericParseStatus;
    using detail::capture::parse_digits;
    using detail::capture::parse_exact_ratio;
    using detail::xmp_datetime::parse_xmp_datetime;
    using detail::xmp_datetime::ParsedXmpDateTime;
    constexpr std::string_view kXmp = "http://ns.adobe.com/xap/1.0/";

    enum class Family : uint8_t { Exif, Iptc, Xmp };
    enum class Type : uint8_t {
        Ascii,
        U8,
        U16,
        PositiveShort,
        U32,
        Iso,
        PositiveRatio,
        URational,
        SRational,
        Date,
        Offset,
        Subseconds,
        Coordinate,
        Reference,
        Altitude,
        Text,
        Rating,
        Lang,
        Bag,
        Seq
    };

    struct Definition final {
        MetadataNamedTag tag;
        Family family;
        Type type;
        uint16_t id;
        std::string_view group;
        std::string_view path;
    };

    constexpr std::string_view type_name(Type type) noexcept
    {
        switch (type) {
        case Type::Ascii: return "ascii";
        case Type::U8: return "u8";
        case Type::U16: return "u16";
        case Type::PositiveShort: return "positive_u16";
        case Type::U32: return "positive_u32";
        case Type::Iso: return "iso_speed";
        case Type::PositiveRatio: return "positive_rational";
        case Type::URational: return "urational";
        case Type::SRational: return "srational";
        case Type::Date: return "datetime";
        case Type::Offset: return "utc_offset";
        case Type::Subseconds: return "subseconds";
        case Type::Coordinate: return "degrees";
        case Type::Reference: return "reference";
        case Type::Altitude: return "metres";
        case Type::Text: return "text";
        case Type::Rating: return "rating";
        case Type::Lang: return "lang_alt";
        case Type::Bag: return "bag";
        case Type::Seq: return "seq";
        }
        return {};
    }

    constexpr Definition exif(std::string_view name, uint16_t id, Type type,
                              std::string_view alias          = {},
                              std::span<const Choice> choices = {}) noexcept
    {
        const std::string_view ifd = name.starts_with("IFD0:")  ? "ifd0"
                                     : name.starts_with("GPS:") ? "gpsifd"
                                                                : "exififd";
        return { { name, alias, type_name(type), false, false, choices },
                 Family::Exif,
                 type,
                 id,
                 ifd,
                 {} };
    }

    constexpr const detail::IptcXmpMappingDescriptor&
    mapping(uint16_t id) noexcept
    {
        for (const auto& item : detail::kIptcXmpMappings) {
            if (item.iptc_dataset == id)
                return item;
        }
        // Missing descriptors are rejected by the compile-time catalog check.
        return detail::kIptcXmpMappings.front();
    }

    constexpr Definition iptc(std::string_view name, uint16_t id) noexcept
    {
        return { { name, {}, "text", mapping(id).repeated },
                 Family::Iptc,
                 Type::Text,
                 id,
                 {},
                 {} };
    }

    constexpr Definition xmp(std::string_view name, std::string_view uri,
                             std::string_view path, Type type,
                             uint16_t dataset = 0U) noexcept
    {
        return { { name,
                   {},
                   type_name(type),
                   type == Type::Seq || type == Type::Bag,
                   type == Type::Lang },
                 Family::Xmp,
                 type,
                 dataset,
                 uri,
                 path };
    }

    constexpr Definition mapped_xmp(std::string_view name, uint16_t id) noexcept
    {
        const auto& item = mapping(id);
        using Shape      = detail::IptcXmpPropertyShape;
        const Type type  = item.shape == Shape::LangAlt ? Type::Lang
                           : item.shape == Shape::Seq   ? Type::Seq
                           : item.shape == Shape::Bag   ? Type::Bag
                                                        : Type::Text;
        return xmp(name, item.schema_ns, item.property_root, type, id);
    }

#include "metadata_named_tags.inc"

    constexpr size_t kTagCount = std::size(kDefinitions);
    constexpr auto catalog() noexcept
    {
        std::array<MetadataNamedTag, kTagCount> tags {};
        for (size_t i = 0U; i < tags.size(); ++i)
            tags[i] = kDefinitions[i].tag;
        return tags;
    }
    constexpr auto kTags = catalog();

    constexpr bool valid_definitions() noexcept
    {
        for (const Definition& def : kDefinitions) {
            if (def.tag.name.find(':') == std::string_view::npos
                || (def.family != Family::Exif && def.id != 0U
                    && mapping(def.id).iptc_dataset != def.id))
                return false;
        }
        return true;
    }
    static_assert(valid_definitions());

    static MetadataNamedResult
    failure(Status status,
            uint32_t field = kInvalidMetadataCreationFieldIndex) noexcept
    {
        MetadataNamedResult result;
        result.status       = status;
        result.failed_field = field;
        return result;
    }

    static char lower(char c) noexcept
    {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
    }

    static bool same(std::string_view a, std::string_view b) noexcept
    {
        if (a.size() != b.size())
            return false;
        for (size_t i = 0U; i < a.size(); ++i)
            if (lower(a[i]) != lower(b[i]))
                return false;
        return true;
    }

    struct Resolved final {
        const Definition* def = nullptr;
        std::string_view language;
        uint32_t ordinal = 0U;
        bool numeric     = false;
        // Fixed before any authoring views are borrowed.
        std::array<char, 128> storage {};
        std::array<URational, 3> components {};
    };

    static bool match_name(std::string_view input, std::string_view name,
                           bool localized, bool short_name,
                           std::string_view* language) noexcept
    {
        if (name.empty())
            return false;
        if (short_name)
            name.remove_prefix(name.find(':') + 1U);
        if (!same(input.substr(0U, name.size()), name))
            return false;
        input.remove_prefix(name.size());
        if (input.empty()) {
            *language = localized ? "x-default" : "";
            return true;
        }
        if (!localized || input.size() < 2U || input.front() != '-')
            return false;
        *language = input.substr(1U);
        if (detail::xmp_structure_language_is_default(*language))
            *language = "x-default";
        return true;
    }

    static Status resolve(std::string_view name, bool preferred,
                          Resolved* result) noexcept
    {
        if (name.ends_with('#')) {
            name.remove_suffix(1U);
            result->numeric = true;
        }
        const size_t colon     = name.find(':');
        const bool unqualified = colon == std::string_view::npos;
        if (unqualified && !preferred)
            return Status::UnknownName;
        const bool exif_group = !unqualified
                                && same(name.substr(0, colon), "EXIF");
        const bool xmp_group = !unqualified
                               && same(name.substr(0, colon), "XMP");
        if (exif_group || xmp_group)
            name.remove_prefix(colon + 1U);
        const bool short_name = unqualified || exif_group || xmp_group;
        bool ambiguous        = false;
        for (const Definition& def : kDefinitions) {
            if (short_name && def.type == Type::Iso)
                continue;
            if ((exif_group && def.family != Family::Exif)
                || (xmp_group && def.family != Family::Xmp))
                continue;
            std::string_view language;
            if (!match_name(name, def.tag.name, def.tag.localized, short_name,
                            &language)
                && !match_name(name, def.tag.alias, def.tag.localized,
                               short_name, &language))
                continue;
            if (result->def) {
                if (result->def->family < def.family)
                    continue;
                if (result->def->family == def.family) {
                    ambiguous = true;
                    continue;
                }
            }
            ambiguous        = false;
            result->def      = &def;
            result->language = language;
        }
        if (!result->def)
            return Status::UnknownName;
        if (ambiguous)
            return Status::AmbiguousName;
        if (result->numeric) {
            switch (result->def->type) {
            case Type::U8:
            case Type::U16:
            case Type::PositiveShort:
            case Type::U32:
            case Type::Iso:
            case Type::PositiveRatio:
            case Type::URational:
            case Type::SRational:
            case Type::Rating: break;
            default: return Status::InvalidValue;
            }
        }
        return Status::Ok;
    }

    static bool ascii(std::string_view text) noexcept
    {
        for (const char c : text)
            if (static_cast<unsigned char>(c) > 127U)
                return false;
        return true;
    }

    static Status number_status(NumericParseStatus status) noexcept
    {
        return status == NumericParseStatus::OutOfRange ? Status::OutOfRange
                                                        : Status::InvalidValue;
    }

    static Status integer_value(const Resolved& field, std::string_view text,
                                MetaValueView* value) noexcept
    {
        const Definition& def = *field.def;
        uint64_t number       = 0U;
        const auto parsed     = parse_digits(text, &number);
        if (parsed != NumericParseStatus::Ok) {
            bool matched = false;
            if (!field.numeric && parsed == NumericParseStatus::Invalid) {
                for (const Choice& choice : def.tag.choices) {
                    if (!same(text, choice.label))
                        continue;
                    if (matched && number != choice.value)
                        return Status::AmbiguousName;
                    number  = choice.value;
                    matched = true;
                }
            }
            if (!matched)
                return number_status(parsed);
        }
        if (number > UINT32_MAX
            || (def.type != Type::U32 && number > UINT16_MAX)
            || (def.type == Type::U8 && number > UINT8_MAX)
            || ((def.type == Type::PositiveShort || def.type == Type::U32)
                && number == 0U))
            return Status::OutOfRange;
        if (def.group == "exififd" && detail::capture_enum_tag(def.id)
            && !detail::capture_enum_code_valid(def.id, number))
            return Status::OutOfRange;
        if (def.type == Type::U8)
            *value = make_value_view_u8(static_cast<uint8_t>(number));
        else if (def.type == Type::U32)
            *value = make_value_view_u32(static_cast<uint32_t>(number));
        else
            *value = make_value_view_u16(static_cast<uint16_t>(number));
        return Status::Ok;
    }

    static Status rational_value(Type type, std::string_view text,
                                 MetaValueView* value) noexcept
    {
        ExactRatio ratio;
        const auto status = parse_exact_ratio(text, type == Type::SRational,
                                              &ratio);
        if (status != NumericParseStatus::Ok)
            return number_status(status);
        if (type == Type::SRational) {
            const uint64_t max = static_cast<uint64_t>(INT32_MAX)
                                 + (ratio.negative ? 1U : 0U);
            if (ratio.numerator > max || ratio.denominator > INT32_MAX)
                return Status::OutOfRange;
            const int64_t n = static_cast<int64_t>(ratio.numerator);
            *value          = make_value_view_srational(
                static_cast<int32_t>(ratio.negative ? -n : n),
                static_cast<int32_t>(ratio.denominator));
        } else {
            if (ratio.numerator > UINT32_MAX || ratio.denominator > UINT32_MAX
                || (type == Type::PositiveRatio && ratio.numerator == 0U))
                return Status::OutOfRange;
            *value = make_value_view_urational(
                static_cast<uint32_t>(ratio.numerator),
                static_cast<uint32_t>(ratio.denominator));
        }
        return Status::Ok;
    }

    struct Plan final {
        std::span<const MetadataAssignment> fields;
        std::vector<Resolved> resolved;
        std::vector<MetadataAuthoringEntry> entries;
        std::vector<uint32_t> owners;
        size_t count     = 0U;
        bool iptc_utf8   = false;
        bool gps_version = false;
        bool full        = false;

        // At most two companions for each of three timestamps, three GPS
        // references, two ISO companions, GPS version and an IPTC declaration.
        explicit Plan(std::span<const MetadataAssignment> input)
            : fields(input)
            , resolved(input.size())
            , entries(input.size() + 13U)
            , owners(entries.size())
        {
        }

        void append(uint32_t index, MetaKeyView key,
                    MetaValueView value) noexcept
        {
            if (count == entries.size()) {
                full = true;
                return;
            }
            entries[count]  = { key, value };
            owners[count++] = index;
        }

        uint32_t native_index(std::string_view ifd, uint16_t tag) const noexcept
        {
            for (uint32_t i = 0; i < resolved.size(); ++i) {
                const Definition& d = *resolved[i].def;
                if (d.family == Family::Exif && d.group == ifd && d.id == tag)
                    return i;
            }
            return kInvalidMetadataCreationFieldIndex;
        }
    };

    static Status date_companion(Plan& plan, uint32_t index, uint16_t tag,
                                 std::string_view text) noexcept
    {
        const uint32_t other = plan.native_index("exififd", tag);
        if (other != kInvalidMetadataCreationFieldIndex)
            return text == plan.fields[other].value ? Status::Ok
                                                    : Status::Conflict;
        plan.append(index, make_exif_tag_key_view("exififd", tag),
                    make_value_view_text(text, TextEncoding::Ascii));
        return Status::Ok;
    }

    static Status date_value(Plan& plan, uint32_t index,
                             std::string_view text) noexcept
    {
        Resolved& field       = plan.resolved[index];
        const Definition& def = *field.def;
        if (text.size() < 19U || text.size() > 35U)
            return Status::InvalidValue;
        char* buffer = field.storage.data();
        std::memcpy(buffer, text.data(), text.size());
        if (buffer[4] == ':' && buffer[7] == ':' && buffer[10] == ' ') {
            buffer[4] = buffer[7] = '-';
            buffer[10]            = 'T';
        }
        ParsedXmpDateTime parsed;
        if (!parse_xmp_datetime({ buffer, text.size() }, &parsed, false)
            || !parsed.has_time)
            return Status::InvalidValue;
        buffer[4] = buffer[7] = ':';
        buffer[10]            = ' ';
        plan.append(index, make_exif_tag_key_view(def.group, def.id),
                    make_value_view_text({ buffer, 19U }, TextEncoding::Ascii));
        const uint16_t group = def.id == 0x9003U   ? 1U
                               : def.id == 0x9004U ? 2U
                                                   : 0U;
        if (parsed.has_utc_offset) {
            const std::string_view zone = text.back() == 'Z'
                                              ? std::string_view("+00:00")
                                              : text.substr(text.size() - 6U);
            const Status status
                = date_companion(plan, index,
                                 static_cast<uint16_t>(0x9010U + group), zone);
            if (status != Status::Ok)
                return status;
        }
        if (parsed.has_subsecond)
            return date_companion(plan, index,
                                  static_cast<uint16_t>(0x9290U + group),
                                  text.substr(20U, parsed.subsecond_size));
        return Status::Ok;
    }

    static Status coordinate(Resolved& field, std::string_view text,
                             char* ref) noexcept
    {
        const bool latitude = field.def->id == 2U;
        if (text.find(',') != std::string_view::npos) {
            return detail::metadata_gps_coordinate(text, latitude,
                                                   &field.components, ref)
                       ? Status::Ok
                       : Status::InvalidValue;
        }
        ExactRatio angle;
        const auto status = parse_exact_ratio(text, true, &angle);
        if (status != NumericParseStatus::Ok)
            return number_status(status);
        const uint64_t degrees = angle.numerator / angle.denominator;
        const uint64_t max     = latitude ? 90U : 180U;
        uint64_t part          = angle.numerator % angle.denominator;
        if (degrees > max || (degrees == max && part != 0U))
            return Status::OutOfRange;
        // Split without a floating-point round trip. Reduce each factor of
        // sixty before multiplying, then check the final TIFF rational.
        uint64_t denominator = angle.denominator;
        field.components[0]  = { static_cast<uint32_t>(degrees), 1U };
        for (unsigned i = 1; i <= 2; ++i) {
            const uint64_t divisor = detail::capture::gcd_u64(denominator, 60U);
            denominator /= divisor;
            const uint64_t factor = 60U / divisor;
            if (part > UINT64_MAX / factor)
                return Status::OutOfRange;
            part *= factor;
            if (i == 1U) {
                field.components[1]
                    = { static_cast<uint32_t>(part / denominator), 1U };
                part %= denominator;
            }
        }
        if (part > UINT32_MAX || denominator > UINT32_MAX)
            return Status::OutOfRange;
        field.components[2] = { static_cast<uint32_t>(part),
                                static_cast<uint32_t>(denominator) };
        const bool negative = text.front() == '-';
        *ref = latitude ? (negative ? 'S' : 'N') : (negative ? 'W' : 'E');
        return Status::Ok;
    }

    static Status gps_value(Plan& plan, uint32_t index,
                            std::string_view text) noexcept
    {
        Resolved& field          = plan.resolved[index];
        const uint16_t tag       = field.def->id;
        const uint16_t ref_tag   = static_cast<uint16_t>(tag - 1U);
        const uint32_t other     = plan.native_index("gpsifd", ref_tag);
        const bool explicit_sign = text.front() == '-' || text.front() == '+'
                                   || text.find(',') != std::string_view::npos;
        MetaValueView value;
        MetaValueView reference;
        if (tag == 6U) {
            const uint8_t code = text.front() == '-' ? 1U : 0U;
            if (text.front() == '-')
                text.remove_prefix(1U);
            if (code != 0U && text.starts_with('+'))
                return Status::InvalidValue;
            const Status status = rational_value(Type::URational, text, &value);
            if (status != Status::Ok)
                return status;
            reference = make_value_view_u8(code);
            if (other != kInvalidMetadataCreationFieldIndex && explicit_sign) {
                MetaValueView supplied;
                const auto parsed = integer_value(plan.resolved[other],
                                                  plan.fields[other].value,
                                                  &supplied);
                if (parsed != Status::Ok || code != supplied.scalar.u64)
                    return Status::Conflict;
            }
        } else {
            char& ref           = field.storage[0];
            const Status status = coordinate(field, text, &ref);
            if (status != Status::Ok)
                return status;
            const std::string_view name(&ref, 1U);
            if (other != kInvalidMetadataCreationFieldIndex && explicit_sign
                && name != plan.fields[other].value)
                return Status::Conflict;
            reference = make_value_view_text(name, TextEncoding::Ascii);
            value     = make_value_view_array(MetaElementType::URational,
                                              std::as_bytes(
                                              std::span(field.components)),
                                              3U);
        }
        if (other == kInvalidMetadataCreationFieldIndex)
            plan.append(index, make_exif_tag_key_view("gpsifd", ref_tag),
                        reference);
        plan.append(index, make_exif_tag_key_view("gpsifd", tag), value);
        return Status::Ok;
    }

    static Status exif_value(Plan& plan, uint32_t index,
                             std::string_view text) noexcept
    {
        const Resolved& field = plan.resolved[index];
        const Definition& def = *field.def;
        if (def.group == "gpsifd") {
            if (!plan.gps_version) {
                static constexpr std::array<uint8_t, 4> kVersion { 2, 3, 0, 0 };
                plan.append(index, make_exif_tag_key_view("gpsifd", 0U),
                            make_value_view_array(MetaElementType::U8,
                                                  std::as_bytes(
                                                      std::span(kVersion)),
                                                  4U));
                plan.gps_version = true;
            }
            if ((def.id == 1U || def.id == 3U || def.id == 5U)
                && plan.native_index("gpsifd",
                                     static_cast<uint16_t>(def.id + 1U))
                       == kInvalidMetadataCreationFieldIndex)
                return Status::Conflict;
        }
        MetaValueView value;
        Status status = Status::Ok;
        switch (def.type) {
        case Type::Iso: {
            uint64_t iso      = 0U;
            const auto parsed = parse_digits(text, &iso);
            if (parsed != NumericParseStatus::Ok)
                return number_status(parsed);
            if (iso == 0U || iso > UINT32_MAX)
                return Status::OutOfRange;
            plan.append(index, make_exif_tag_key_view("exififd", 0x8827),
                        make_value_view_u16(static_cast<uint16_t>(
                            iso < 65535U ? iso : 65535U)));
            plan.append(index, make_exif_tag_key_view("exififd", 0x8830),
                        make_value_view_u16(3U));
            plan.append(index, make_exif_tag_key_view("exififd", 0x8833),
                        make_value_view_u32(static_cast<uint32_t>(iso)));
            return Status::Ok;
        }
        case Type::Coordinate:
        case Type::Altitude: return gps_value(plan, index, text);
        case Type::Date: return date_value(plan, index, text);
        case Type::PositiveShort:
        case Type::U8:
        case Type::U16:
        case Type::U32:
            status = integer_value(field, text, &value);
            if (status == Status::Ok && def.group == "gpsifd" && def.id == 5U
                && value.scalar.u64 > 1U)
                return Status::OutOfRange;
            break;
        case Type::PositiveRatio:
        case Type::URational:
        case Type::SRational:
            status = rational_value(def.type, text, &value);
            break;
        case Type::Reference:
            if (text.size() != 1U
                || !detail::gps_reference_code_valid(def.id, text.front()))
                return Status::InvalidValue;
            value = make_value_view_text(text, TextEncoding::Ascii);
            break;
        case Type::Offset: {
            char buffer[] = "2000-01-01T00:00:00+00:00";
            if (text.size() != 6U)
                return Status::InvalidValue;
            std::memcpy(buffer + 19, text.data(), 6U);
            ParsedXmpDateTime parsed;
            if (!parse_xmp_datetime({ buffer, 25U }, &parsed, false)
                || !parsed.has_utc_offset)
                return Status::InvalidValue;
            value = make_value_view_text(text, TextEncoding::Ascii);
            break;
        }
        case Type::Subseconds: {
            uint64_t number = 0U;
            if (text.size() > 9U
                || parse_digits(text, &number) != NumericParseStatus::Ok)
                return Status::InvalidValue;
            value = make_value_view_text(text, TextEncoding::Ascii);
            break;
        }
        case Type::Ascii:
            if (!ascii(text))
                return Status::InvalidValue;
            value = make_value_view_text(text, TextEncoding::Ascii);
            break;
        default: return Status::Unsupported;
        }
        if (status == Status::Ok)
            plan.append(index, make_exif_tag_key_view(def.group, def.id),
                        value);
        return status;
    }

    static bool valid_descriptive(uint16_t dataset,
                                  std::string_view text) noexcept
    {
        if (dataset == 10U)
            return text.size() == 1U && text[0] >= '1' && text[0] <= '8';
        if (dataset == 100U && text.size() != 2U && text.size() != 3U)
            return false;
        if (dataset == 100U || dataset == 15U) {
            for (char c : text) {
                if (!(c >= 'A' && c <= 'Z')
                    && !(dataset == 15U && c >= 'a' && c <= 'z'))
                    return false;
            }
        }
        return true;
    }

    static Status iptc_value(Plan& plan, uint32_t index,
                             std::string_view text) noexcept
    {
        const Definition& def = *plan.resolved[index].def;
        if (text.size() > mapping(def.id).max_bytes)
            return Status::LimitExceeded;
        if (!valid_descriptive(def.id, text))
            return Status::InvalidValue;
        const bool utf8 = !ascii(text);
        if (utf8 && !plan.iptc_utf8) {
            static constexpr std::array<std::byte, 3> kUtf8 {
                std::byte { 0x1b }, std::byte { 0x25 }, std::byte { 0x47 }
            };
            plan.append(index, make_iptc_dataset_key_view(1U, 90U),
                        make_value_view_bytes(kUtf8));
            plan.iptc_utf8 = true;
        }
        plan.append(index, make_iptc_dataset_key_view(2U, def.id),
                    make_value_view_text(text, utf8 ? TextEncoding::Utf8
                                                    : TextEncoding::Ascii));
        return Status::Ok;
    }

    static Status xmp_value(Plan& plan, uint32_t index,
                            std::string_view text) noexcept
    {
        Resolved& field       = plan.resolved[index];
        const Definition& def = *field.def;
        if (def.type == Type::Rating && text != "-1"
            && (text.size() != 1U || text[0] < '0' || text[0] > '5'))
            return Status::OutOfRange;
        if (!valid_descriptive(def.id, text))
            return Status::InvalidValue;
        std::string_view path = def.path;
        if (def.tag.repeatable || def.tag.localized) {
            constexpr std::string_view marker = "[@xml:lang=";
            if (path.size() + marker.size() + field.language.size() + 6U
                > field.storage.size())
                return Status::LimitExceeded;
            char* begin = field.storage.data();
            std::memcpy(begin, path.data(), path.size());
            char* next = begin + path.size();
            if (def.tag.repeatable) {
                *next++ = '[';
                const auto result
                    = std::to_chars(next, begin + field.storage.size() - 1U,
                                    field.ordinal);
                if (result.ec != std::errc {})
                    return Status::LimitExceeded;
                next = result.ptr;
            } else {
                std::memcpy(next, marker.data(), marker.size());
                next += marker.size();
                std::memcpy(next, field.language.data(), field.language.size());
                next += field.language.size();
            }
            *next++ = ']';
            path    = { begin, static_cast<size_t>(next - begin) };
            detail::XmpStructurePath parsed;
            if (!detail::xmp_structure_parse_path(path, 2U,
                                                  kMetadataCreationMaxFields,
                                                  &parsed))
                return Status::InvalidValue;
        }
        plan.append(index, make_xmp_property_key_view(def.group, path),
                    make_value_view_text(text, TextEncoding::Utf8));
        return Status::Ok;
    }

    static MetadataNamedResult check_sensitivity(const Plan& plan) noexcept
    {
        std::array<bool, 7> present {};
        std::array<uint64_t, 7> values {};
        std::array<uint32_t, 7> owners {};
        uint32_t extended = kInvalidMetadataCreationFieldIndex;
        for (size_t i = 0U; i < plan.count; ++i) {
            const auto& item = plan.entries[i];
            if (item.key.kind != MetaKeyKind::ExifTag
                || item.key.data.exif_tag.ifd != "exififd")
                continue;
            const uint16_t id = item.key.data.exif_tag.tag;
            if (id != 0x8827U && (id < 0x8830U || id > 0x8835U))
                continue;
            const size_t n = id == 0x8827U ? 0U : id - 0x8830U + 1U;
            if (present[n])
                return failure(Status::Conflict, plan.owners[i]);
            present[n] = true;
            owners[n]  = plan.owners[i];
            values[n]  = item.value.scalar.u64;
            if (n != 0U)
                extended = owners[n];
        }
        if (extended == kInvalidMetadataCreationFieldIndex)
            return {};
        const size_t error = detail::sensitivity_group_error(present, values);
        if (error < present.size())
            return failure(Status::Conflict,
                           error == 0U ? extended : owners[error]);
        return {};
    }

    static MetadataNamedResult
    plan_fields(Plan& plan, const MetadataNamedOptions& options) noexcept
    {
        uint64_t remaining = options.max_text_bytes;
        std::array<uint32_t, kTagCount> counts {};
        for (uint32_t i = 0U; i < plan.fields.size(); ++i) {
            const MetadataAssignment input = plan.fields[i];
            if (input.name.size() > kMetadataNamedMaxNameBytes
                || input.value.size() > kMetadataCreationMaxTextBytesPerField
                || input.name.size() > remaining
                || input.value.size() > remaining - input.name.size())
                return failure(Status::LimitExceeded, i);
            remaining -= input.name.size() + input.value.size();
            Resolved& field     = plan.resolved[i];
            const Status status = resolve(input.name, options.preferred,
                                          &field);
            if (status != Status::Ok)
                return failure(status, i);
            field.ordinal
                = ++counts[static_cast<size_t>(field.def - kDefinitions)];
            if (field.ordinal > 1U && !field.def->tag.repeatable) {
                if (!field.def->tag.localized)
                    return failure(Status::Duplicate, i);
                for (uint32_t j = 0; j < i; ++j) {
                    if (plan.resolved[j].def == field.def
                        && detail::xmp_structure_language_equal(
                            field.language, plan.resolved[j].language))
                        return failure(Status::Duplicate, i);
                }
            }
            if (input.value.empty()
                || !detail::metadata_logical_text_is_valid(input.value))
                return failure(Status::InvalidValue, i);
        }

        for (uint32_t i = 0U; i < plan.fields.size(); ++i) {
            const std::string_view value = plan.fields[i].value;
            Status status                = Status::Unsupported;
            switch (plan.resolved[i].def->family) {
            case Family::Exif: status = exif_value(plan, i, value); break;
            case Family::Iptc: status = iptc_value(plan, i, value); break;
            case Family::Xmp: status = xmp_value(plan, i, value); break;
            }
            if (status != Status::Ok)
                return failure(status, i);
            if (plan.full)
                return failure(Status::LimitExceeded, i);
        }
        return check_sensitivity(plan);
    }
}  // namespace

std::span<const MetadataNamedTag>
metadata_creation_tags() noexcept
{
    return kTags;
}

MetadataNamedResult
create_named_metadata(std::span<const MetadataAssignment> fields,
                      MetaStore* output,
                      const MetadataNamedOptions& options) noexcept
{
    if (!output)
        return failure(Status::NullOutput);
    if (options.max_fields > kMetadataCreationMaxFields
        || options.max_text_bytes > kMetadataCreationMaxTotalTextBytes)
        return failure(Status::InvalidOptions);
    if (fields.size() > options.max_fields)
        return failure(Status::LimitExceeded, options.max_fields);
    Plan plan(fields);
    MetadataNamedResult result = plan_fields(plan, options);
    if (!result.ok())
        return result;
    const auto made
        = create_metadata_store(std::span(plan.entries).first(plan.count),
                                output);
    if (!made.ok()) {
        result.status = made.status == MetadataAuthoringStatus::LimitExceeded
                            ? Status::LimitExceeded
                            : Status::ValidationFailed;
        result.validation_issue = made.validation_issue;
        if (made.failed_entry < plan.count)
            result.failed_field = plan.owners[made.failed_entry];
        return result;
    }
    result.entries_created = made.entries_created;
    return result;
}

const char*
metadata_named_status_name(MetadataNamedStatus status) noexcept
{
    switch (status) {
    case Status::Ok: return "ok";
    case Status::NullOutput: return "null_output";
    case Status::InvalidOptions: return "invalid_options";
    case Status::LimitExceeded: return "limit_exceeded";
    case Status::UnknownName: return "unknown_name";
    case Status::AmbiguousName: return "ambiguous_name";
    case Status::InvalidValue: return "invalid_value";
    case Status::OutOfRange: return "out_of_range";
    case Status::Duplicate: return "duplicate";
    case Status::Conflict: return "conflict";
    case Status::ValidationFailed: return "validation_failed";
    case Status::Unsupported: return "unsupported";
    }
    return "unknown";
}

}  // namespace openmeta
