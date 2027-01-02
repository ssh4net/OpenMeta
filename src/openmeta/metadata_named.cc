// SPDX-License-Identifier: Apache-2.0

#include "openmeta/metadata_named.h"
#include "openmeta/meta_edit.h"
#include "openmeta/metadata_reconcile.h"
#include "openmeta/metadata_translation.h"

#include "metadata_capture_fields_internal.h"
#include "metadata_exif_text_authoring_internal.h"
#include "metadata_gps_fields_internal.h"
#include "metadata_iptc_datetime_internal.h"
#include "metadata_logical_field_internal.h"
#include "metadata_named_capture_internal.h"
#include "metadata_named_coordinate_internal.h"
#include "metadata_named_editing_internal.h"
#include "metadata_named_exif_internal.h"
#include "metadata_named_xmp_internal.h"
#include "metadata_ratio_internal.h"
#include "metadata_reconcile_exif_internal.h"
#include "metadata_text_fields_internal.h"
#include "metadata_translation_iptc_xmp_mapping_internal.h"
#include "xmp_datetime_internal.h"
#include "xmp_structure_internal.h"

#include <array>
#include <charconv>
#include <cstring>
#include <limits>
#include <type_traits>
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

    constexpr std::string_view kXmpMm = "http://ns.adobe.com/xap/1.0/mm/";

    enum class Family : uint8_t { Exif, Iptc, Xmp, Jpeg, Png };
    enum class Type : uint8_t {
        Ascii,
        ExifText,
        Version,
        Development,
        Utf8,
        UserComment,
        Learning,
        SubjectArea,
        SubjectPoint,
        Capture,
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
        GpsTime,
        GpsDate,
        Prefixed,
        Lens,
        IptcDate,
        IptcTime,
        XmpDate,
        Boolean,
        Uri,
        Text,
        Rating,
        Lang,
        SceneCode,
        SubjectCode,
        ModelAge,
        PlusTerm,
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
        // A nonzero limit denotes an IIM field outside the one-to-one
        // descriptive table (a timestamp member or native text).
        uint16_t native_limit = 0U;
    };

    constexpr std::string_view type_name(Type type) noexcept
    {
        switch (type) {
        case Type::Ascii: return "ascii";
        case Type::ExifText: return "exif_text";
        case Type::Version: return "version";
        case Type::Development: return "development_type";
        case Type::Utf8: return "utf8";
        case Type::UserComment: return "user_comment";
        case Type::Learning: return "learning_pairs";
        case Type::SubjectArea: return "subject_area";
        case Type::SubjectPoint: return "ushort2";
        case Type::Capture:
            return {};  // The capture leaf defines its own type.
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
        case Type::GpsTime: return "utc_time";
        case Type::GpsDate: return "utc_date";
        case Type::Lens: return "lens_specification";
        case Type::Prefixed: return "ascii_comment";
        case Type::IptcDate: return "iptc_date";
        case Type::IptcTime: return "iptc_time";
        case Type::XmpDate: return "xmp_date";
        case Type::Boolean: return "boolean";
        case Type::Uri: return "uri";
        case Type::Text: return "text";
        case Type::Rating: return "rating";
        case Type::Lang: return "lang_alt";
        case Type::SceneCode: return "scene_code";
        case Type::SubjectCode: return "subject_code";
        case Type::ModelAge: return "nonnegative_integer";
        case Type::PlusTerm: return "plus_uri";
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

    constexpr Definition native_iptc(std::string_view name, uint16_t id,
                                     uint16_t limit, Type type = Type::Text,
                                     bool repeated = false) noexcept
    {
        return { { name, {}, type_name(type), repeated },
                 Family::Iptc,
                 type,
                 id,
                 {},
                 {},
                 limit };
    }

    constexpr Definition xmp(std::string_view name, std::string_view uri,
                             std::string_view path, Type type,
                             uint16_t dataset       = 0U,
                             std::string_view alias = {}) noexcept
    {
        return { { name, alias, type_name(type),
                   type == Type::Seq || type == Type::Bag
                       || type == Type::ModelAge || type == Type::SceneCode
                       || type == Type::SubjectCode,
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

    constexpr Definition contact(std::string_view name, std::string_view alias,
                                 std::string_view path) noexcept
    {
        Definition def = xmp(name, detail::kIptcXmpNsIptcCore, path,
                             Type::Text);
        def.tag.alias  = alias;
        return def;
    }

    constexpr Definition png(std::string_view name, std::string_view keyword,
                             std::string_view alias = {},
                             Type type              = Type::Text) noexcept
    {
        const auto label = type == Type::XmpDate ? "iso_date" : type_name(type);
        return { { name, alias, label, keyword == "Collection", true },
                 Family::Png,
                 type,
                 0U,
                 {},
                 keyword };
    }

#include "metadata_named_tags.inc"

    constexpr auto kDefinitions = [] {
        std::array<Definition, std::size(kSimpleDefinitions)
                                   + std::size(detail::kNamedCaptureTags)>
            all {};
        size_t pos = 0U;
        for (const auto& def : kSimpleDefinitions)
            all[pos++] = def;
        for (const auto& tag : detail::kNamedCaptureTags)
            all[pos++] = { tag,           Family::Exif,
                           Type::Capture, detail::named_capture_tag(tag.name),
                           "exififd",     {} };
        return all;
    }();

    constexpr size_t kTagCount = std::size(kDefinitions);
    constexpr auto catalog() noexcept
    {
        std::array<MetadataNamedTag,
                   kTagCount + std::size(detail::kNamedStructuredTags)>
            tags {};
        for (size_t i = 0U; i < kTagCount; ++i)
            tags[i] = kDefinitions[i].tag;
        for (size_t i = 0U; i < std::size(detail::kNamedStructuredTags); ++i)
            tags[kTagCount + i] = detail::kNamedStructuredTags[i];
        return tags;
    }
    constexpr auto kTags = catalog();

    constexpr bool valid_definitions() noexcept
    {
        for (const Definition& def : kDefinitions) {
            if (def.tag.name.find(':') == std::string_view::npos
                || (def.type == Type::Capture && !def.id)
                || (def.family != Family::Exif && def.id != 0U
                    && !def.native_limit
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
        std::array<URational, 4> lens {};
        std::vector<std::byte> encoded;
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
            *language = {};
            return true;
        }
        if (!localized || input.size() < 2U || input.front() != '-')
            return false;
        *language = input.substr(1U);
        return true;
    }

    static Status resolve(std::string_view name, bool preferred,
                          bool native_iptc, Resolved* result) noexcept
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
            // Preserve the established preferred DateCreated (Photoshop
            // XMP). Native dates use a distinct grammar and explicit group.
            if (unqualified && def.family == Family::Iptc && def.id == 55U)
                continue;
            if (short_name
                && (def.type == Type::Iso || def.family == Family::Jpeg
                    || def.family == Family::Png))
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
            if (def.family == Family::Xmp && def.tag.localized
                && (language.empty()
                    || detail::xmp_structure_language_is_default(language)))
                language = "x-default";
            result->language = language;
        }
        if (!result->def)
            return Status::UnknownName;
        if (ambiguous)
            return Status::AmbiguousName;
        // Keep a qualified group authoritative. On targets without IIM,
        // unqualified Keywords and similar names use their XMP equivalent.
        if (unqualified && !native_iptc
            && result->def->family == Family::Iptc) {
            const auto dataset = result->def->id;
            for (const Definition& def : kDefinitions) {
                if (def.family == Family::Xmp && def.id == dataset) {
                    result->def = &def;
                    if (def.tag.localized)
                        result->language = "x-default";
                    break;
                }
            }
        }
        if (result->numeric) {
            switch (result->def->type) {
            case Type::Capture:
                if (result->def->tag.choices.empty())
                    return Status::InvalidValue;
                break;
            case Type::Development:
            case Type::U8:
            case Type::U16:
            case Type::PositiveShort:
            case Type::U32:
            case Type::Iso:
            case Type::PositiveRatio:
            case Type::URational:
            case Type::SRational:
            case Type::ModelAge:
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
        if (def.group == "exififd" && def.id >= 0xa40fU && def.id <= 0xa412U
            && number > (def.id == 0xa412U ? 3U : 1U))
            return Status::OutOfRange;
        if ((def.group == "ifd0" && def.id == 0x0112U
             && (number < 1U || number > 8U))
            || (def.group == "ifd0" && def.id == 0x0128U
                && (number < 1U || number > 3U))
            || (def.group == "exififd" && def.id == 0xA210U
                && (number < 1U || number > 5U)))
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

    struct IptcPair final {
        bool complete_day = false;
        uint32_t time     = kInvalidMetadataCreationFieldIndex;
    };

    struct Plan final {
        std::span<const MetadataAssignment> fields;
        std::vector<Resolved> resolved;
        detail::NamedXmpPlan structures;
        detail::NamedCapturePlan capture;
        detail::NamedExifRequirements exif;
        std::vector<MetadataAuthoringEntry> entries;
        std::vector<uint32_t> owners;
        size_t count     = 0U;
        std::array<IptcPair, 2U> dates {};
        bool iptc_utf8   = false;
        bool gps_version = false;
        bool full        = false;

        // At most two companions for each of three timestamps, five GPS
        // references, two ISO companions, GPS version and an IPTC declaration.
        explicit Plan(std::span<const MetadataAssignment> input)
            : fields(input)
            , resolved(input.size())
            , entries(input.size() + 15U)
            , owners(entries.size())
        {
        }

        void append(uint32_t index,
                    const MetadataAuthoringEntry& entry) noexcept
        {
            if (count == entries.size()) {
                full = true;
                return;
            }
            entries[count]  = entry;
            owners[count++] = index;
        }

        void append(uint32_t index, MetaKeyView key,
                    MetaValueView value) noexcept
        {
            append(index, { key, value });
        }

        uint32_t native_index(std::string_view ifd, uint16_t tag) const noexcept
        {
            for (uint32_t i = 0; i < resolved.size(); ++i) {
                if (!resolved[i].def)
                    continue;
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
        const bool latitude = field.def->id == 2U || field.def->id == 20U;
        if (text.find(',') != std::string_view::npos) {
            return detail::metadata_gps_coordinate(text, latitude,
                                                   &field.components, ref)
                       ? Status::Ok
                       : Status::InvalidValue;
        }
        bool negative = false;
        const NumericParseStatus status
            = detail::metadata_named_decimal_coordinate(text, latitude,
                                                        &field.components,
                                                        &negative);
        if (status != NumericParseStatus::Ok)
            return number_status(status);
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

    static Status lens_value(Resolved& field, std::string_view text,
                             MetaValueView* value) noexcept
    {
        // Fixed order: minimum and maximum focal lengths followed by the
        // corresponding maximum apertures. An unknown aperture is 0/0.
        for (size_t i = 0; i < field.lens.size(); ++i) {
            const auto end   = text.find_first_of(" ,");
            const auto token = text.substr(0, end);
            if (token.empty())
                return Status::InvalidValue;
            if (i >= 2U && token == "0/0") {
                field.lens[i] = { 0U, 0U };
            } else {
                MetaValueView part;
                const auto status = rational_value(Type::PositiveRatio, token,
                                                   &part);
                if (status != Status::Ok)
                    return status;
                field.lens[i] = part.scalar.ur;
            }
            if (i + 1U == field.lens.size()) {
                if (end != text.npos)
                    return Status::InvalidValue;
                break;
            }
            if (end == text.npos)
                return Status::InvalidValue;
            text.remove_prefix(end + 1U);
            while (text.starts_with(' '))
                text.remove_prefix(1U);
        }
        *value = make_value_view_array(MetaElementType::URational,
                                       std::as_bytes(std::span(field.lens)),
                                       4U);
        return Status::Ok;
    }

    static Status gps_clock(Resolved& field, std::string_view text,
                            MetaValueView* value) noexcept
    {
        ParsedXmpDateTime date;
        if (field.def->type == Type::GpsDate) {
            if (text.size() != 10U)
                return Status::InvalidValue;
            auto* data = field.storage.data();
            std::memcpy(data, text.data(), text.size());
            if (data[4] == ':' && data[7] == ':')
                data[4] = data[7] = '-';
            if (!parse_xmp_datetime({ data, text.size() }, &date, false))
                return Status::InvalidValue;
            data[4] = data[7] = ':';
            *value            = make_value_view_text({ data, text.size() },
                                                     TextEncoding::Ascii);
            return Status::Ok;
        }
        if (!detail::metadata_gps_utc_clock(text, &field.components))
            return Status::InvalidValue;
        *value
            = make_value_view_array(MetaElementType::URational,
                                    std::as_bytes(std::span(field.components)),
                                    3U);
        return Status::Ok;
    }

    static Status exif_value(Plan& plan, uint32_t index,
                             std::string_view text) noexcept
    {
        Resolved& field       = plan.resolved[index];
        const Definition& def = *field.def;
        auto& req              = plan.exif;
        constexpr auto missing = kInvalidMetadataCreationFieldIndex;
        if (def.group == "exififd" && req.development == missing
            && (detail::development_correction_tag(def.id) || def.id == 0x9287U))
            req.development = index;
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
            // Latitude, longitude and altitude can derive their references.
            // For speed, heading and distance, callers choose the unit or
            // frame explicitly. Never guess a measurement system.
            uint16_t companion = 0U;
            switch (def.id) {
            case 1U:
            case 3U:
            case 5U:
            case 12U:
            case 14U:
            case 16U:
            case 19U:
            case 21U:
            case 23U:
            case 25U: companion = static_cast<uint16_t>(def.id + 1U); break;
            case 13U:
            case 15U:
            case 17U:
            case 24U:
            case 26U: companion = static_cast<uint16_t>(def.id - 1U); break;
            default: break;
            }
            if (companion
                && plan.native_index("gpsifd", companion)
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
        case Type::Lens: status = lens_value(field, text, &value); break;
        case Type::Development:
        case Type::Learning:
            if (field.numeric && text.find_first_of(", ") != text.npos)
                return Status::InvalidValue;
            status = detail::named_exif_words(def.id, text, &field.encoded,
                                              &value, nullptr);
            break;
        case Type::SubjectArea:
        case Type::SubjectPoint: {
            auto& geometry = def.type == Type::SubjectPoint ? req.location
                                                            : req.area;
            geometry.field = index;
            status = detail::named_exif_words(def.id, text, &field.encoded,
                                              &value, &geometry);
            break;
        }
        case Type::Version:
            value = make_value_view_bytes(std::as_bytes(std::span(text)));
            break;
        case Type::ExifText:
        case Type::Utf8:
        case Type::UserComment: {
            bool plain = false;
            if (!detail::exif_text_valid(text, &plain)
                || text.starts_with("\xef\xbb\xbf"))
                return Status::InvalidValue;
            if (def.type == Type::UserComment) {
                if (!plain)
                    req.unicode_comment = index;
                detail::encode_exif_user_comment(text, plain, req.version,
                                                 &field.encoded);
                value = make_value_view_bytes(field.encoded);
                break;
            }
            if ((!plain || detail::exif3_text_tag(def.id))
                && req.version3 == missing) {
                req.version3                 = index;
                req.version3_for_legacy_text = !detail::exif3_text_tag(def.id)
                                               && def.type != Type::Utf8;
            }
            if (def.id == 0x013bU)
                req.supplies_artist = true;
            if (def.id == 0x0131U)
                req.supplies_software = true;
            if ((def.id == 0xa437U || def.id == 0xa438U)
                && req.artist == missing)
                req.artist = index;
            if (def.id >= 0xa439U && def.id <= 0xa43cU
                && req.software == missing)
                req.software = index;
            const bool utf8 = !plain || def.type == Type::Utf8;
            value = make_value_view_text(text, utf8 ? TextEncoding::Utf8
                                                    : TextEncoding::Ascii);
            if (utf8) {
                MetadataAuthoringEntry authored {
                    make_exif_tag_key_view(def.group, def.id), value
                };
                authored.wire_type  = { WireFamily::Tiff, 129U };
                authored.wire_count = static_cast<uint32_t>(text.size() + 1U);
                plan.append(index, authored);
                return Status::Ok;
            }
            break;
        }
        case Type::GpsTime:
        case Type::GpsDate: status = gps_clock(field, text, &value); break;
        case Type::Prefixed: {
            if (!ascii(text))
                return Status::InvalidValue;
            field.encoded.resize(8U + text.size());
            std::memcpy(field.encoded.data(), "ASCII\0\0", 8U);
            std::memcpy(field.encoded.data() + 8U, text.data(), text.size());
            value = make_value_view_bytes(field.encoded);
            break;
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

    // Normalize only separators and complete missing date components with
    // IIM unknowns. A missing zone stays absent. Never round a fraction.
    static bool iptc_date(Resolved& field, std::string_view* text,
                          IptcPair* pair) noexcept
    {
        const auto input = *text;
        auto& out        = field.storage;
        if (input.size() == 8U) {
            std::memcpy(out.data(), input.data(), 8U);
        } else {
            if (input.size() != 4U && input.size() != 7U && input.size() != 10U)
                return false;
            std::memcpy(out.data(), input.data(), 4U);
            std::memset(out.data() + 4U, '0', 4U);
            if (input.size() >= 7U) {
                if (input[4] != '-' && input[4] != ':')
                    return false;
                std::memcpy(out.data() + 4U, input.data() + 5U, 2U);
            }
            if (input.size() == 10U) {
                if (input[7] != input[4])
                    return false;
                std::memcpy(out.data() + 6U, input.data() + 8U, 2U);
            }
        }
        *text                   = { out.data(), 8U };
        const uint8_t precision = detail::iptc_date_precision(*text);
        pair->complete_day      = precision == 3U;
        return precision != 0U;
    }

    static bool iptc_time(Resolved& field, std::string_view* text) noexcept
    {
        auto input = *text;
        auto& out  = field.storage;
        if (input.size() >= 8U && input[2] == ':' && input[5] == ':') {
            for (size_t i = 0U; i < 3U; ++i)
                std::memcpy(out.data() + 2U * i, input.data() + 3U * i, 2U);
            input.remove_prefix(8U);
        } else if (input.size() >= 6U) {
            std::memcpy(out.data(), input.data(), 6U);
            input.remove_prefix(6U);
        } else {
            return false;
        }
        if (input == "Z")
            input = "+0000";
        if (input.size() == 6U && input[3] == ':') {
            std::memcpy(out.data() + 6U, input.data(), 3U);
            std::memcpy(out.data() + 9U, input.data() + 4U, 2U);
        } else if (input.size() == 5U) {
            std::memcpy(out.data() + 6U, input.data(), 5U);
        } else if (!input.empty()) {
            return false;
        }
        *text = { out.data(), input.empty() ? 6U : 11U };
        return detail::valid_iptc_time(*text);
    }

    static Status iptc_value(Plan& plan, uint32_t index,
                             std::string_view text) noexcept
    {
        auto& field           = plan.resolved[index];
        const Definition& def = *field.def;
        if (def.type == Type::IptcDate) {
            if (!iptc_date(field, &text, &plan.dates[def.id == 55U ? 0U : 1U]))
                return Status::InvalidValue;
        } else if (def.type == Type::IptcTime) {
            if (!iptc_time(field, &text))
                return Status::InvalidValue;
            plan.dates[def.id == 60U ? 0U : 1U].time = index;
        }
        const uint16_t limit = def.native_limit ? def.native_limit
                                                : mapping(def.id).max_bytes;
        if (text.size() > limit)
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

    static bool plus_term(std::string_view property,
                          std::string_view input) noexcept
    {
        // PLUS closed choices are stored as complete vocabulary URIs.
        constexpr std::string_view prefix = "http://ns.useplus.org/ldf/vocab/";
        if (!input.starts_with(prefix))
            return false;
        input.remove_prefix(prefix.size());
        if (property == "CopyrightStatus")
            return input == "CS-PRO" || input == "CS-PUB" || input == "CS-UNK";
        if (property == "ModelReleaseStatus")
            return input == "MR-NON" || input == "MR-NAP" || input == "MR-UMR"
                   || input == "MR-LMR";
        if (property == "PropertyReleaseStatus")
            return input == "PR-NON" || input == "PR-NAP" || input == "PR-UPR"
                   || input == "PR-LPR";
        if (property == "MinorModelAgeDisclosure")
            return input == "AG-UNK" || input == "AG-U14"
                   || (input.size() == 6U && input.starts_with("AG-A")
                       && input[5] >= '0' && input[5] <= '9'
                       && input >= "AG-A15" && input <= "AG-A25");
        return property == "DataMining"
               && (input == "DMI-UNSPECIFIED" || input == "DMI-ALLOWED"
                   || input == "DMI-PROHIBITED"
                   || input == "DMI-PROHIBITED-AIMLTRAINING"
                   || input == "DMI-PROHIBITED-GENAIMLTRAINING"
                   || input == "DMI-PROHIBITED-EXCEPTSEARCHENGINEINDEXING"
                   || input == "DMI-PROHIBITED-SEECONSTRAINT"
                   || input == "DMI-PROHIBITED-SEEEMBEDDEDRIGHTSEXPR"
                   || input == "DMI-PROHIBITED-SEELINKEDRIGHTSEXPR");
    }

    static Status xmp_value(Plan& plan, uint32_t index,
                            std::string_view text) noexcept
    {
        Resolved& field       = plan.resolved[index];
        const Definition& def = *field.def;
        if (def.type == Type::ModelAge || def.type == Type::U32) {
            uint64_t value    = 0U;
            const auto status = parse_digits(text, &value);
            if (status != NumericParseStatus::Ok)
                return number_status(status);
            if (value > UINT32_MAX || (def.type == Type::U32 && value == 0U))
                return Status::OutOfRange;
        } else if (def.type == Type::PlusTerm) {
            if (!plus_term(def.path, text))
                return Status::InvalidValue;
        } else if (def.type == Type::SceneCode
                   || def.type == Type::SubjectCode) {
            // NewsCodes are fixed-width strings. Keep leading zeroes and
            // leave membership in the caller's vocabulary to the caller.
            const size_t width = def.type == Type::SceneCode ? 6U : 8U;
            if (text.size() != width
                || text.find_first_not_of("0123456789")
                       != std::string_view::npos)
                return Status::InvalidValue;
        } else if (def.type == Type::Boolean) {
            if (same(text, "true") || text == "1")
                text = "True";
            else if (same(text, "false") || text == "0")
                text = "False";
            else
                return Status::InvalidValue;
        }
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

    static MetadataNamedResult plan_fields(Plan& plan,
                                           const MetadataNamedOptions& options,
                                           bool native_iptc) noexcept
    {
        uint64_t remaining = options.max_text_bytes;
        const Status schema = detail::validate_named_xmp_options(options,
                                                                 &remaining);
        if (schema != Status::Ok)
            return failure(schema);
        size_t companions = 0U;
        std::vector<uint32_t> structured;
        std::vector<uint32_t> capture;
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
                                          native_iptc, &field);
            if (status == Status::UnknownName
                && input.name.starts_with("XMP-")) {
                if (structured.empty())
                    structured.reserve(plan.fields.size());
                structured.push_back(i);
                continue;
            }
            if (status != Status::Ok)
                return failure(status, i);
            if (field.def->family == Family::Jpeg
                && input.value.size() > kMetadataJpegCommentMaxBytes)
                return failure(Status::LimitExceeded, i);
            if (field.def->family == Family::Png && !field.language.empty()) {
                if (!detail::xmp_structure_language_valid(field.language))
                    return failure(Status::InvalidValue, i);
                ++companions;
            }
            field.ordinal
                = ++counts[static_cast<size_t>(field.def - kDefinitions.data())];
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
            if (field.def->type == Type::Version) {
                uint32_t version = 0U;
                if (!detail::exif_version(std::as_bytes(std::span(input.value)),
                                          &version)
                    || version == 0U
                    || (field.def->id == 0xa000U && version != 100U))
                    return failure(Status::InvalidValue, i);
                if (field.def->id == 0x9000U) {
                    plan.exif.version       = version;
                    plan.exif.version_field = i;
                }
            } else if (field.def->type == Type::Capture) {
                if (field.numeric
                    && input.value.find_first_not_of("0123456789")
                           != input.value.npos)
                    return failure(Status::InvalidValue, i);
                capture.push_back(i);
            }
        }

        if (!capture.empty()) {
            // Canonicalize aliases after resolving the whole request. Keep
            // source indexes intact for errors and first-contributor order.
            std::vector<MetadataAssignment> canonical(plan.fields.begin(),
                                                      plan.fields.end());
            for (uint32_t i : capture)
                canonical[i].name = plan.resolved[i].def->tag.name;
            const auto result = detail::plan_named_capture(canonical, capture,
                                                           &plan.capture);
            if (!result.ok())
                return result;
        }
        if (!structured.empty()) {
            const auto result = detail::plan_named_xmp(plan.fields, structured,
                                                       options,
                                                       &plan.structures);
            if (!result.ok())
                return result;
            if (plan.structures.entries.size() < structured.size())
                return failure(Status::ValidationFailed);
            companions += plan.structures.entries.size() - structured.size();
        }
        if (companions != 0U) {
            plan.entries.resize(plan.entries.size() + companions);
            plan.owners.resize(plan.entries.size());
        }

        size_t next = 0U;
        size_t next_capture = 0U;
        for (uint32_t i = 0U; i < plan.fields.size(); ++i) {
            if (!plan.resolved[i].def) {
                // Each selected field contributes a leaf, preceded by any
                // new parent declarations. Keep native assignment order.
                const auto& entries = plan.structures.entries;
                if (next == entries.size() || entries[next].field != i)
                    return failure(Status::ValidationFailed, i);
                do {
                    plan.append(i, entries[next++].entry);
                } while (next < entries.size() && entries[next].field == i);
                if (plan.full)
                    return failure(Status::LimitExceeded, i);
                continue;
            }
            const std::string_view value = plan.fields[i].value;
            const auto& def              = *plan.resolved[i].def;
            if (def.type == Type::Capture) {
                const auto& entries = plan.capture.entries;
                if (next_capture < entries.size()
                    && entries[next_capture].field == i) {
                    const auto& entry = entries[next_capture++].entry;
                    plan.append(i, entry);
                    if (plan.full)
                        return failure(Status::LimitExceeded, i);
                    if (detail::composite_tag(entry.key.data.exif_tag.tag)
                        && plan.exif.composite
                               == kInvalidMetadataCreationFieldIndex)
                        plan.exif.composite = i;
                }
                continue;
            }
            if (def.type == Type::XmpDate) {
                ParsedXmpDateTime date;
                if (!parse_xmp_datetime(value, &date, true))
                    return failure(Status::InvalidValue, i);
            } else if (def.type == Type::Uri
                       && !detail::named_absolute_uri(value)) {
                return failure(Status::InvalidValue, i);
            }
            Status status                = Status::Unsupported;
            switch (def.family) {
            case Family::Exif: status = exif_value(plan, i, value); break;
            case Family::Iptc: status = iptc_value(plan, i, value); break;
            case Family::Xmp: status = xmp_value(plan, i, value); break;
            case Family::Jpeg:
                plan.append(i, make_comment_key_view(),
                            make_value_view_text(value, TextEncoding::Utf8));
                status = Status::Ok;
                break;
            case Family::Png: {
                const auto& field  = plan.resolved[i];
                const auto keyword = def.path;
                if (!field.language.empty())
                    plan.append(i, make_png_text_key_view(keyword, "language"),
                                make_value_view_text(field.language,
                                                     TextEncoding::Ascii));
                plan.append(i, make_png_text_key_view(keyword, "text"),
                            make_value_view_text(value, TextEncoding::Utf8));
                status = Status::Ok;
                break;
            }
            }
            if (status != Status::Ok)
                return failure(status, i);
            if (plan.full)
                return failure(Status::LimitExceeded, i);
        }
        if (next_capture != plan.capture.entries.size())
            return failure(Status::ValidationFailed);
        // Check both pairs after assignment so time may precede the date.
        for (const auto& pair : plan.dates) {
            if (pair.time != kInvalidMetadataCreationFieldIndex
                && !pair.complete_day)
                return failure(Status::InvalidValue, pair.time);
        }
        return check_sensitivity(plan);
    }

    using SyncField = MetadataReconcileField;
    using Mapping   = MetadataDescriptiveTranslationMapping;

    static SyncField sync_group(const Definition& def) noexcept
    {
        if (def.family == Family::Exif) {
            if (def.group == "ifd0") {
                switch (def.id) {
                case 0x010EU: return SyncField::Description;
                case 0x013BU: return SyncField::Creator;
                case 0x8298U: return SyncField::Rights;
                default: break;
                }
            } else if (def.group == "exififd"
                       && (def.id == 0x9004U || def.id == 0x9012U
                           || def.id == 0x9292U)) {
                return SyncField::CreationTimestamp;
            }
            return SyncField::None;
        }
        if ((def.group == kXmp && def.path == "CreateDate")
            || (def.family == Family::Iptc && (def.id == 62U || def.id == 63U)))
            return SyncField::CreationTimestamp;
        switch (def.id) {
        case 5U: return SyncField::Title;
        case 25U: return SyncField::Keywords;
        case 80U: return SyncField::Creator;
        case 116U: return SyncField::Rights;
        case 120U: return SyncField::Description;
        default: return SyncField::None;
        }
    }

    // A translation pass may reorder the store or add native companions.
    // Resolve diagnostics against the original assignments, never a derived ID.
    static MetadataNamedResult sync_failure(const Plan& plan, Status status,
                                            SyncField group,
                                            Mapping target) noexcept
    {
        for (size_t i = plan.fields.size(); i > 0U; --i) {
            if (!plan.resolved[i - 1U].def)
                continue;
            const auto& def = *plan.resolved[i - 1U].def;
            if ((group != SyncField::None && sync_group(def) == group)
                || (target != Mapping::None && def.family != Family::Exif
                    && def.id && !def.native_limit
                    && mapping(def.id).mapping == target))
                return failure(status, static_cast<uint32_t>(i - 1U));
        }
        return failure(status);
    }

    template<class T> static Status sync_status(T code) noexcept
    {
        if (code == T::EntryLimitExceeded || code == T::OperationLimitExceeded
            || code == T::SourceLimitExceeded || code == T::ValueTooLong)
            return Status::LimitExceeded;
        if constexpr (std::is_same_v<T, MetadataReconcileStatus>) {
            if (code == T::Conflict || code == T::AmbiguousSource
                || code == T::SourceEncodingConflict)
                return Status::Conflict;
            if (code == T::UnsupportedPrecision
                || code == T::UnsupportedSourceShape)
                return Status::Unsupported;
        } else if constexpr (std::is_same_v<T, MetadataIptcToXmpStatus>) {
            if (code == T::DestinationConflict
                || code == T::SourceEncodingConflict)
                return Status::Conflict;
        } else if (code == T::NativeConflict
                   || code == T::NativeEncodingConflict) {
            return Status::Conflict;
        }
        return Status::ValidationFailed;
    }

    static bool created_pair(const Definition& def) noexcept
    {
        return (def.family == Family::Iptc && (def.id == 55U || def.id == 60U))
               || (def.group == detail::kIptcXmpNsPhotoshop
                   && def.path == "DateCreated");
    }

    // Photoshop DateCreated describes the creation of the content. It
    // never votes on CreateDate, the separate digitization timestamp.
    static MetadataNamedResult synchronize_created(MetaStore* store,
                                                   bool from_iptc,
                                                   uint32_t index) noexcept
    {
        MetaStore next;
        if (from_iptc) {
            MetadataIptcDateToXmpOptions options;
            options.digital_creation = false;
            const auto status
                = translate_iptc_dates_to_xmp(*store, options, &next).status;
            using Code = MetadataIptcDateToXmpStatus;
            if (status == Code::DestinationConflict)
                return failure(Status::Conflict, index);
            if (status == Code::UnsupportedPrecision)
                return failure(Status::Unsupported, index);
            if (status != Code::Ok)
                return failure(Status::ValidationFailed, index);
        } else {
            MetadataDateTranslationOptions options;
            options.source_mode = MetadataDateTranslationSourceMode::All;
            options.create_date_to_exif_digitized        = false;
            options.create_date_to_iptc_digital_creation = false;
            options.date_time_original_to_exif_original  = false;
            const auto status
                = translate_xmp_creation_dates(*store, options, &next).status;
            using Code = MetadataDateTranslationStatus;
            if (status == Code::NativeConflict)
                return failure(Status::Conflict, index);
            if (status == Code::UnsupportedPrecision)
                return failure(Status::Unsupported, index);
            if (status != Code::Ok)
                return failure(Status::ValidationFailed, index);
        }
        *store = std::move(next);
        return {};
    }

    static MetadataNamedResult synchronize_fields(const Plan& plan,
                                                  MetaStore* store,
                                                  bool native_iptc) noexcept
    {
        bool descriptive = false, timestamp = false, iptc = false, xmp = false;
        bool from_iptc   = false;
        uint32_t created = kInvalidMetadataCreationFieldIndex;
        for (uint32_t i = 0U; i < plan.resolved.size(); ++i) {
            const auto& field = plan.resolved[i];
            if (!field.def)
                continue;
            const auto& def  = *field.def;
            const auto group = sync_group(def);
            if (created_pair(def)) {
                created = i;
                from_iptc |= def.family == Family::Iptc;
            } else if (group == SyncField::CreationTimestamp)
                timestamp = true;
            else if (group != SyncField::None)
                descriptive = true;
            else if (def.family == Family::Iptc && !def.native_limit)
                iptc = true;
            else if (def.family == Family::Xmp && def.id != 0U)
                xmp = true;
        }
        if (descriptive) {
            MetadataReconcileOptions options;
            options.enable_exif_bridge = true;
            options.participate_iptc   = native_iptc;
            const auto result = reconcile_descriptive_metadata(*store, options,
                                                               store);
            if (result.status != MetadataReconcileStatus::Ok)
                return sync_failure(plan, sync_status(result.status),
                                    result.failed_field, Mapping::None);
        }
        // The five shared groups above have already voted. Send only the
        // remaining editorial/location groups through the two translators.
        if (iptc) {
            MetadataIptcToXmpOptions options;
            options.title = options.description = options.creators = false;
            options.keywords = options.copyright = false;
            MetaStore next;
            const auto result = translate_iptc_to_xmp(*store, options, &next);
            if (result.status != MetadataIptcToXmpStatus::Ok)
                return sync_failure(plan, sync_status(result.status),
                                    SyncField::None, result.failed_mapping);
            *store = std::move(next);
        }
        if (xmp && native_iptc) {
            MetadataIptcTranslationOptions options;
            options.source_mode = MetadataDescriptiveTranslationSourceMode::All;
            options.title_to_iptc_object_name
                = options.description_to_iptc_caption = false;
            options.creators_to_iptc_bylines = options.keywords_to_iptc_keywords
                = false;
            options.copyright_to_iptc_copyright = false;
            MetaStore next;
            const auto result = translate_xmp_iptc_metadata(*store, options,
                                                            &next);
            if (result.status != MetadataDescriptiveTranslationStatus::Ok)
                return sync_failure(plan, sync_status(result.status),
                                    SyncField::None, result.failed_mapping);
            *store = std::move(next);
        }
        if (created != kInvalidMetadataCreationFieldIndex && native_iptc) {
            const auto result = synchronize_created(store, from_iptc, created);
            if (!result.ok())
                return result;
        }
        if (timestamp) {
            MetadataCreationTimestampReconcileOptions options;
            options.participate_iptc = native_iptc;
            const auto result = reconcile_creation_timestamp(*store, options,
                                                             store);
            if (result.status != MetadataReconcileStatus::Ok)
                return sync_failure(plan, sync_status(result.status),
                                    SyncField::CreationTimestamp,
                                    Mapping::None);
        }
        return {};
    }
    static detail::NamedEditTarget
    edit_target(const Definition& def, std::string_view language) noexcept
    {
        using Kind = MetaKeyKind;
        if (def.family == Family::Exif)
            return { Kind::ExifTag, def.group, def.id };
        if (def.family == Family::Iptc)
            return { Kind::IptcDataset, {}, def.id, {}, {}, def.tag.repeatable };
        if (def.tag.localized && language.empty())
            language = "x-default";
        return { Kind::XmpProperty, def.group, 0U,
                 def.path,          language,  def.tag.repeatable };
    }

    static void edit_peers(const Definition& def, bool native_iptc,
                           detail::NamedEditField* selected)
    {
        const auto sync = sync_group(def);
        if (created_pair(def)) {
            if (def.family == Family::Iptc)
                selected->targets.push_back({ MetaKeyKind::XmpProperty,
                                              detail::kIptcXmpNsPhotoshop, 0U,
                                              "DateCreated" });
            else if (native_iptc) {
                selected->targets.push_back(
                    { MetaKeyKind::IptcDataset, {}, 55U });
                selected->targets.push_back(
                    { MetaKeyKind::IptcDataset, {}, 60U });
            }
            return;
        }
        if (sync == SyncField::CreationTimestamp) {
            if (def.family != Family::Exif)
                selected->targets.push_back(
                    { MetaKeyKind::ExifTag, "exififd", 0x9004U });
            if (def.family != Family::Xmp)
                selected->targets.push_back(
                    { MetaKeyKind::XmpProperty, kXmp, 0U, "CreateDate" });
            if (native_iptc && def.family != Family::Iptc)
                for (const uint16_t id : std::array<uint16_t, 2U> { 62U, 63U })
                    selected->targets.push_back(
                        { MetaKeyKind::IptcDataset, {}, id });
            return;
        }
        if (sync == SyncField::None
            && (def.family == Family::Exif || def.id == 0U || def.native_limit))
            return;
        for (const auto& alias : detail::kExifAliases)
            if (alias.field == sync)
                selected->targets.push_back({ MetaKeyKind::XmpProperty,
                                              alias.schema_ns, 0U,
                                              alias.path });
        for (const Definition& peer : kSimpleDefinitions) {
            if (def.family == peer.family
                || (peer.family == Family::Iptc && !native_iptc)
                || peer.family == Family::Png || peer.family == Family::Jpeg)
                continue;
            const bool matching = sync != SyncField::None
                                      ? sync_group(peer) == sync
                                      : peer.family != Family::Exif
                                            && def.id == peer.id;
            if (matching)
                selected->targets.push_back(edit_target(peer, {}));
        }
    }

    // Require the entire property name for record deletion. A child name
    // such as PersonInImageWDetails[1]/PersonName cannot delete siblings.
    static Status record_target(std::string_view name,
                                const MetadataNamedOptions& options,
                                bool removing,
                                detail::NamedEditTarget* out) noexcept
    {
        const auto root  = name.substr(0U, name.find_first_of("[/"));
        const auto colon = root.find(':');
        if (colon == root.npos || colon <= 4U || colon + 1U == root.size())
            return Status::UnknownName;
        const auto property = root.substr(colon + 1U);
        const auto prefix   = root.substr(4U, colon - 4U);
        std::string_view uri;
        for (const auto& ns : options.xmp_namespaces)
            if (ns.prefix == prefix)
                uri = ns.uri;
        if (!uri.empty()) {
            // A declared array of records is removed as a whole. Its
            // container declaration alone looks like a simple text list.
            if (removing && name == root) {
                for (const auto& field : options.xmp_fields) {
                    if (field.name.starts_with(root)
                        && field.name.find_first_of("[/") == root.size()) {
                        *out = { MetaKeyKind::XmpProperty,
                                 uri,
                                 0U,
                                 property,
                                 {},
                                 false,
                                 true };
                        return Status::Ok;
                    }
                }
            }
            for (const auto& field : options.xmp_fields) {
                std::string_view language;
                if (name.starts_with(field.name)
                    && match_name(name, field.name,
                                  field.kind == XmpContainerKind::LangAlt,
                                  false, &language)
                    && field.name.find_first_of("[/") == name.npos
                    && field.kind != XmpContainerKind::Struct) {
                    if (field.kind == XmpContainerKind::LangAlt) {
                        if (language.empty()
                            || detail::xmp_structure_language_is_default(
                                language))
                            language = "x-default";
                        else if (!detail::xmp_structure_language_valid(language))
                            return Status::InvalidValue;
                    }
                    const bool list = field.kind == XmpContainerKind::Bag
                                      || field.kind == XmpContainerKind::Seq;
                    *out = { MetaKeyKind::XmpProperty,      uri,      0U,
                             field.name.substr(colon + 1U), language, list };
                    return Status::Ok;
                }
            }
        }
        if (removing && name != root)
            return Status::Unsupported;
        bool known = false;
        if (!uri.empty()) {
            for (const auto& field : options.xmp_fields)
                known |= field.name.substr(0U, field.name.find_first_of("[/"))
                         == root;
        } else {
            for (const auto& tag : detail::kNamedStructuredTags)
                known |= tag.name.substr(0U, tag.name.find_first_of("[/"))
                         == root;
            if (prefix == "iptcExt")
                uri = detail::kNamedIptcExt;
            else if (prefix == "plus")
                uri = detail::kNamedPlus;
            else if (prefix == "mwg-rs")
                uri = detail::kNamedMwg;
            else if (root == "XMP-iptcCore:CreatorContactInfo") {
                uri   = detail::kIptcXmpNsIptcCore;
                known = true;
            }
        }
        if (!known || uri.empty())
            return Status::UnknownName;
        *out = { MetaKeyKind::XmpProperty, uri, 0U, property, {}, false, true };
        return Status::Ok;
    }

}  // namespace

MetadataNamedResult
detail::describe_named_edits(MetadataNamedEditMode mode,
                             std::span<const MetadataAssignment> fields,
                             const MetadataNamedOptions& options,
                             bool native_iptc, NamedEditPlan* plan) noexcept
{
    using Mode          = MetadataNamedEditMode;
    const bool removing = mode == Mode::Remove;
    std::array<IptcPair, 2U> dates {};
    // Value-bearing requests have already passed build_named_store. Removed
    // names go through the same limits and resolver without inventing values.
    uint64_t remaining = options.max_text_bytes;
    if (removing) {
        if (options.max_fields > kMetadataCreationMaxFields
            || options.max_text_bytes > kMetadataCreationMaxTotalTextBytes)
            return failure(Status::InvalidOptions);
        if (fields.size() > options.max_fields)
            return failure(Status::LimitExceeded, options.max_fields);
        const auto schema = validate_named_xmp_options(options, &remaining);
        if (schema != Status::Ok)
            return failure(schema);
    }
    plan->fields.reserve(fields.size());
    for (uint32_t i = 0U; i < fields.size(); ++i) {
        const auto& [name, value] = fields[i];
        if (removing) {
            if (name.size() > kMetadataNamedMaxNameBytes
                || name.size() > remaining)
                return failure(Status::LimitExceeded, i);
            remaining -= name.size();
            if (!value.empty() || name.ends_with('#'))
                return failure(Status::InvalidValue, i);
        }
        Resolved field;
        const Status status = resolve(name, options.preferred, native_iptc,
                                      &field);
        NamedEditField selected { i, {} };
        if (status == Status::UnknownName && name.starts_with("XMP-")) {
            NamedEditTarget key {};
            const auto looked_up = record_target(name, options, removing, &key);
            if (looked_up != Status::Ok)
                return failure(looked_up, i);
            selected.targets.push_back(key);
        } else if (removing && status == Status::UnknownName
                   && name.find('/') == name.npos
                   && named_capture_tag(name) != 0U) {
            selected.targets.push_back(
                { MetaKeyKind::ExifTag, "exififd", named_capture_tag(name) });
        } else if (status != Status::Ok) {
            return failure(status, i);
        } else {
            const auto& def = *field.def;
            if (removing && def.type == Type::Capture
                && name.find('/') != name.npos)
                return failure(Status::Unsupported, i);
            if (!field.language.empty()
                && !xmp_structure_language_valid(field.language))
                return failure(Status::InvalidValue, i);
            if (def.family == Family::Jpeg) {
                if (plan->comment == kInvalidMetadataCreationFieldIndex)
                    plan->comment = i;
                else if (removing)
                    return failure(Status::Duplicate, i);
                continue;
            }
            if (def.family == Family::Png) {
                if (mode == Mode::Append && !def.tag.repeatable)
                    return failure(Status::Unsupported, i);
                if (removing)
                    for (const auto& item : plan->png)
                        if (item.keyword == def.path
                            && xmp_structure_language_equal(item.language,
                                                            field.language))
                            return failure(Status::Duplicate, i);
                plan->png.push_back({ def.path, field.language, value, i });
                continue;
            }
            if (!native_iptc && def.family == Family::Iptc)
                return failure(Status::Unsupported, i);
            selected.targets.push_back(edit_target(def, field.language));
            // Replacing the day without a time clears the stale companion.
            // A standalone time removal may only affect the native field.
            if (def.type == Type::IptcDate) {
                const uint16_t time = def.id == 55U ? 60U : 63U;
                selected.targets.push_back(
                    { MetaKeyKind::IptcDataset, {}, time });
                dates[def.id == 55U ? 0U : 1U].complete_day = true;
            } else if (def.type == Type::IptcTime) {
                dates[def.id == 60U ? 0U : 1U].time = i;
                // Replacing a date-only value may supply its first time.
                if (mode == Mode::Replace) {
                    const uint16_t day = def.id == 60U ? 55U : 62U;
                    selected.targets.push_back(
                        { MetaKeyKind::IptcDataset, {}, day });
                }
            }
            if (options.synchronize
                && (field.language.empty()
                    || xmp_structure_language_is_default(field.language)))
                edit_peers(def, native_iptc, &selected);
        }
        const auto& target = selected.targets.front();
        if (mode == Mode::Append && !target.list)
            return failure(Status::Unsupported, i);
        const auto same_target = [&](const NamedEditField& previous) {
            const auto& old = previous.targets.front();
            return target.kind == old.kind && target.group == old.group
                   && target.id == old.id && target.path == old.path
                   && xmp_structure_language_equal(target.language,
                                                   old.language);
        };
        bool repeated = false;
        for (const auto& prior : plan->fields)
            if (same_target(prior)) {
                repeated = true;
                break;
            }
        if (!repeated)
            plan->fields.push_back(std::move(selected));
        else if (removing)
            return failure(Status::Duplicate, i);
    }
    // Removing just the time must not silently erase a peer's date.
    if (removing && options.synchronize) {
        for (const auto& pair : dates)
            if (pair.time != kInvalidMetadataCreationFieldIndex
                && !pair.complete_day)
                return failure(Status::Unsupported, pair.time);
    }
    return {};
}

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
    return detail::build_named_store(fields, output, options, nullptr);
}

MetadataNamedResult
detail::build_named_store(std::span<const MetadataAssignment> fields,
                          MetaStore* output,
                          const MetadataNamedOptions& options,
                          NamedRegionBounds* bounds, bool native_iptc,
                          NamedExifRequirements* requirements) noexcept
{
    if (!output)
        return failure(Status::NullOutput);
    if (options.max_fields > kMetadataCreationMaxFields
        || options.max_text_bytes > kMetadataCreationMaxTotalTextBytes)
        return failure(Status::InvalidOptions);
    if (fields.size() > options.max_fields)
        return failure(Status::LimitExceeded, options.max_fields);
    Plan plan(fields);
    MetadataNamedResult result = plan_fields(plan, options, native_iptc);
    if (!result.ok())
        return result;
    result = detail::check_named_exif_request(plan.exif,
                                              requirements != nullptr);
    if (!result.ok())
        return result;
    MetaStore staged;
    const auto made
        = create_metadata_store(std::span(plan.entries).first(plan.count),
                                options.synchronize ? &staged : output);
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
    if (options.synchronize) {
        result = synchronize_fields(plan, &staged, native_iptc);
        if (!result.ok())
            return result;
        // Reconciliation may leave deletion intents for absent timestamp
        // companions. A fresh store must not expose or create those fields.
        bool has_tombstone = false;
        for (const Entry& entry : staged.entries())
            has_tombstone |= any(entry.flags, EntryFlags::Deleted);
        if (has_tombstone) {
            staged = compact(staged);
            if (staged.resource_limit_exceeded())
                return failure(Status::LimitExceeded);
        }
        result.entries_created = static_cast<uint32_t>(staged.entries().size());
        *output                = std::move(staged);
    }
    if (bounds)
        *bounds = plan.structures.bounds;
    if (requirements)
        *requirements = plan.exif;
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
