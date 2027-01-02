// SPDX-License-Identifier: Apache-2.0

#include "metadata_named_xmp_internal.h"

#include "metadata_logical_field_internal.h"
#include "metadata_named_coordinate_internal.h"
#include "xmp_datetime_internal.h"
#include "xmp_prefix_internal.h"
#include "xmp_structure_internal.h"

#include <algorithm>
#include <charconv>
#include <utility>

namespace openmeta {

bool
metadata_named_xmp_kind(std::string_view type, XmpContainerKind* kind) noexcept
{
    if (!kind)
        return false;
    if (type == "text")
        *kind = XmpContainerKind::None;
    else if (type == "struct")
        *kind = XmpContainerKind::Struct;
    else if (type == "bag")
        *kind = XmpContainerKind::Bag;
    else if (type == "seq")
        *kind = XmpContainerKind::Seq;
    else if (type == "lang_alt")
        *kind = XmpContainerKind::LangAlt;
    else
        return false;
    return true;
}

namespace detail {
    namespace {

        using Kind   = XmpContainerKind;
        using Status = MetadataNamedStatus;
        using View   = std::string_view;

        constexpr XmpStructureLimits kLimits {};

        static bool array_kind(Kind kind) noexcept
        {
            return kind == Kind::Seq || kind == Kind::Bag;
        }

        static View namespace_uri(const MetadataNamedOptions& options,
                                  View prefix) noexcept
        {
            for (const auto& ns : options.xmp_namespaces)
                if (ns.prefix == prefix)
                    return ns.uri;
            return {};
        }

        static bool language_suffix(View name, View base) noexcept
        {
            return name.size() > base.size() + 1U && name.starts_with(base)
                   && name[base.size()] == '-';
        }

        static const MetadataNamedXmpField*
        declaration(const MetadataNamedOptions& options, View name) noexcept
        {
            for (const auto& field : options.xmp_fields)
                if (field.name == name)
                    return &field;
            return nullptr;
        }

        static bool has_records(const MetadataNamedOptions& options,
                                View name) noexcept
        {
            for (const auto& field : options.xmp_fields)
                if (field.name.starts_with(name)
                    && field.name.substr(name.size()).starts_with("[]/"))
                    return true;
            return false;
        }

        // Keep the reader's canonical URI-based path for custom cross-namespace
        // fields. A display prefix supplied for this request never becomes identity.
        static bool
        append_component(std::string& out, View part, View root,
                         const MetadataNamedOptions& options) noexcept
        {
            const size_t colon = part.find(':');
            if (colon != View::npos && part != kXmpItemTypeQualifier) {
                const View prefix = part.substr(0, colon);
                const View uri    = prefix == "stArea" && root == kNamedMwg
                                        ? kNamedArea
                                        : namespace_uri(options, prefix);
                if (prefix == "xml" || prefix.starts_with("nsu_")
                    || uri == root)
                    return false;
                if (!uri.empty()) {
                    if (out.size() + 4U + 2U * uri.size()
                        > kLimits.max_path_bytes)
                        return false;
                    constexpr char hex[] = "0123456789abcdef";
                    out += "nsu_";
                    for (const char c : uri) {
                        const auto b = static_cast<unsigned char>(c);
                        out += hex[b >> 4U];
                        out += hex[b & 15U];
                    }
                    part.remove_prefix(colon);
                }
            }
            if (part.size() > kLimits.max_path_bytes - out.size())
                return false;
            out += part;
            return true;
        }

        struct Matched final {
            View name;
            View uri;
            View language;
            Kind kind     = Kind::None;
            bool declared = false;
            View type;
        };

        struct Pattern final {
            std::array<View, kXmpStructureMaxDepth> indices {};
            uint8_t count = 0;
            std::string name;
        };

        // Numeric selectors always identify enclosing records. The terminal list
        // ordinal is assigned from input order, just as it is for dc:creator.
        static Status match_pattern(View input, Pattern* parsed) noexcept
        {
            parsed->name.reserve(input.size());
            while (!input.empty()) {
                const size_t open = input.find('[');
                parsed->name.append(input.substr(0U, open));
                if (open == View::npos)
                    break;
                if (parsed->count == parsed->indices.size())
                    return Status::LimitExceeded;
                const size_t close = input.find(']', open + 1U);
                if (close == View::npos
                    || !input.substr(close).starts_with("]/"))
                    return Status::InvalidValue;
                const View digits = input.substr(open + 1U, close - open - 1U);
                if (digits.empty() || digits.front() < '1'
                    || digits.front() > '9')
                    return Status::InvalidValue;
                uint32_t index = 0;
                const auto converted
                    = std::from_chars(digits.data(),
                                      digits.data() + digits.size(), index);
                if (converted.ptr != digits.data() + digits.size())
                    return Status::InvalidValue;
                if (converted.ec != std::errc {}
                    || index > kMetadataCreationMaxFields)
                    return Status::OutOfRange;
                parsed->indices[parsed->count++] = digits;
                parsed->name += "[]";
                input.remove_prefix(close + 1U);
            }
            return Status::Ok;
        }

        static bool matches(View pattern, View name, Kind kind,
                            Matched* match) noexcept
        {
            if (name != pattern
                && (kind != Kind::LangAlt || !language_suffix(pattern, name)))
                return false;
            match->kind = kind;
            match->name = name;
            if (kind == Kind::LangAlt) {
                match->language = pattern == name
                                      ? View("x-default")
                                      : pattern.substr(name.size() + 1U);
                if (xmp_structure_language_is_default(match->language))
                    match->language = "x-default";
            }
            return true;
        }

        static Status lookup(const MetadataNamedOptions& options, View pattern,
                             Matched* match) noexcept
        {
            for (const auto& shape : kNamedXmpShapes) {
                if (!matches(pattern, shape.name, shape.kind, match))
                    continue;
                match->type = shape.value_type;
                match->uri  = shape.name.starts_with("XMP-iptcExt:")
                                  ? kNamedIptcExt
                                  : kNamedPlus;
                return Status::Ok;
            }
            for (const auto& tag : kNamedStructuredTags) {
                const Kind kind = tag.repeatable  ? Kind::Bag
                                  : tag.localized ? Kind::LangAlt
                                                  : Kind::None;
                if (!matches(pattern, tag.name, kind, match))
                    continue;
                match->type = tag.type;
                if (tag.name.starts_with("XMP-mwg-rs:")) {
                    match->uri      = kNamedMwg;
                    match->declared = true;
                } else if (tag.name.starts_with("XMP-iptcExt:"))
                    match->uri = kNamedIptcExt;
                else
                    match->uri = kNamedPlus;
                return Status::Ok;
            }
            for (const auto& field : options.xmp_fields) {
                if (!matches(pattern, field.name, field.kind, match))
                    continue;
                if (field.kind == Kind::Struct
                    || (array_kind(field.kind)
                        && has_records(options, field.name)))
                    return Status::InvalidValue;
                match->uri = namespace_uri(
                    options, field.name.substr(4U, field.name.find(':') - 4U));
                match->declared = true;
                return Status::Ok;
            }
            return Status::UnknownName;
        }

        struct Layout final {
            std::array<Kind, kXmpStructureMaxDepth> order {};
            uint8_t components = 0;
        };

        // Use the same grammar for schema validation and for actual values. A
        // declaration is checked with index 1 even if it has no assignment.
        static bool build_path(const MetadataNamedOptions& options,
                               const Matched& match, const Pattern* pattern,
                               std::string* out, Layout* layout) noexcept
        {
            const View name = match.name;
            size_t begin    = name.find(':') + 1U;
            uint8_t ordinal = 0U;
            while (begin < name.size()) {
                if (layout->components >= layout->order.size())
                    return false;
                const size_t slash = name.find('/', begin);
                const size_t end   = slash == View::npos ? name.size() : slash;
                View part          = name.substr(begin, end - begin);
                const bool record  = part.ends_with("[]");
                if (record) {
                    if (slash == View::npos)
                        return false;
                    part.remove_suffix(2U);
                }
                if (part.empty() || part.find_first_of("[]") != View::npos)
                    return false;
                if (!out->empty())
                    *out += '/';
                if (out->size() > kLimits.max_path_bytes
                    || !append_component(*out, part, match.uri, options))
                    return false;
                Kind kind = match.kind;
                if (slash != View::npos) {
                    kind = record ? Kind::Bag : Kind::Struct;
                    if (match.declared && match.uri != kNamedMwg) {
                        const auto* parent = declaration(
                            options, name.substr(0, end - (record ? 2U : 0U)));
                        if (record && (!parent || !array_kind(parent->kind)))
                            return false;
                        if (!record && parent && parent->kind != Kind::Struct)
                            return false;
                        if (parent)
                            kind = parent->kind;
                    }
                }
                layout->order[layout->components++] = kind;
                if (record) {
                    if (pattern && ordinal >= pattern->count)
                        return false;
                    *out += '[';
                    *out += pattern ? pattern->indices[ordinal] : View("1");
                    *out += ']';
                    ++ordinal;
                }
                if (slash == View::npos)
                    break;
                begin = slash + 1U;
            }
            return !out->empty() && out->size() <= kLimits.max_path_bytes
                   && !name.ends_with('/')
                   && (!pattern || pattern->count == ordinal);
        }

        static bool
        valid_declaration(const MetadataNamedOptions& options,
                          const MetadataNamedXmpField& field) noexcept
        {
            const auto name  = field.name;
            const size_t sep = name.find(':');
            if (!name.starts_with("XMP-") || sep == View::npos || sep <= 4U
                || sep + 1U == name.size() || field.kind > Kind::LangAlt)
                return false;
            const View uri = namespace_uri(options, name.substr(4U, sep - 4U));
            if (uri.empty())
                return false;
            const Matched match { name, uri, {}, field.kind, true, {} };
            Layout layout;
            std::string path;
            if (!build_path(options, match, nullptr, &path, &layout))
                return false;
            if (field.kind == Kind::LangAlt)
                path += "[@xml:lang=x-default]";
            else if (array_kind(field.kind))
                path += "[1]";
            XmpStructurePath parsed;
            return path.size() <= kLimits.max_path_bytes
                   && xmp_structure_parse_path(path, kLimits.max_depth,
                                               kLimits.max_array_index, &parsed)
                   && (parsed.segments[parsed.depth - 1U].token
                           != kXmpItemTypeQualifier
                       || field.kind == Kind::None);
        }

        struct Record final {
            View uri;
            View path;
            View member;
            uint32_t index;
            uint32_t field;
        };

        static bool record_less(const Record& a, const Record& b) noexcept
        {
            if (a.uri != b.uri)
                return a.uri < b.uri;
            if (a.path != b.path)
                return a.path < b.path;
            if (a.index != b.index)
                return a.index < b.index;
            return a.field < b.field;
        }

        static MetadataNamedResult
        check_record_order(std::vector<Record>* records) noexcept
        {
            // Sparse values would be compacted by RDF serialization, so they cannot
            // reliably be used to identify the same record in a create-only replay.
            std::sort(records->begin(), records->end(), record_less);
            const Record* prev = nullptr;
            for (const auto& record : *records) {
                const bool same = prev && prev->uri == record.uri
                                  && prev->path == record.path;
                if (record.index > (same ? prev->index + 1U : 1U))
                    return { Status::InvalidValue, record.field };
                prev = &record;
            }
            return {};
        }

        static bool record_named(const Record& record, View uri,
                                 View name) noexcept
        {
            if (record.uri != uri)
                return false;
            const size_t slash = record.path.rfind('/');
            return record.path.substr(slash == View::npos ? 0U : slash + 1U)
                   == name;
        }

        static MetadataNamedResult
        check_record_limits(const std::vector<Record>& records) noexcept
        {
            for (const auto& record : records)
                for (const auto& limit : kNamedRecordLimits)
                    if (record_named(record, limit.uri, limit.record)
                        && record.index > limit.maximum)
                        return { Status::OutOfRange, record.field };
            return {};
        }

        static MetadataNamedResult
        check_record_requirements(const std::vector<Record>& records) noexcept
        {
            size_t begin = 0U;
            while (begin < records.size()) {
                size_t end = begin + 1U;
                while (end < records.size()
                       && records[end].uri == records[begin].uri
                       && records[end].path == records[begin].path
                       && records[end].index == records[begin].index)
                    ++end;
                for (const auto& requirement : kNamedRequiredRecordMembers) {
                    if (!record_named(records[begin], requirement.uri,
                                      requirement.record))
                        continue;
                    bool present = false;
                    for (size_t i = begin; i < end; ++i)
                        present |= records[i].member == requirement.member;
                    if (!present)
                        return { Status::InvalidValue, records[begin].field };
                }
                for (const auto& pair : kNamedPairedRecordMembers) {
                    if (!record_named(records[begin], pair.uri, pair.record))
                        continue;
                    uint32_t first_field  = kInvalidMetadataCreationFieldIndex;
                    uint32_t second_field = kInvalidMetadataCreationFieldIndex;
                    for (size_t i = begin; i < end; ++i) {
                        if (records[i].member == pair.first)
                            first_field = records[i].field;
                        else if (records[i].member == pair.second)
                            second_field = records[i].field;
                    }
                    const bool first_present
                        = first_field != kInvalidMetadataCreationFieldIndex;
                    const bool second_present
                        = second_field != kInvalidMetadataCreationFieldIndex;
                    if (first_present != second_present)
                        return { Status::InvalidValue,
                                 first_present ? first_field : second_field };
                }
                begin = end;
            }
            return {};
        }

        struct Container final {
            View uri;
            View path;
            Kind kind;
            uint32_t field;
        };

        static bool container_less(const Container& a,
                                   const Container& b) noexcept
        {
            if (a.uri != b.uri)
                return a.uri < b.uri;
            if (a.path != b.path)
                return a.path < b.path;
            return a.field < b.field;
        }

        static bool entry_less(const NamedXmpEntry& a,
                               const NamedXmpEntry& b) noexcept
        {
            if (a.field != b.field)
                return a.field < b.field;
            return a.entry.key.data.xmp_property.property_path.size()
                   < b.entry.key.data.xmp_property.property_path.size();
        }

        static MetadataNamedResult
        add_containers(std::vector<Container>* parents,
                       NamedXmpPlan* plan) noexcept
        {
            std::sort(parents->begin(), parents->end(), container_less);
            const Container* prev = nullptr;
            for (const auto& parent : *parents) {
                if (prev && parent.uri == prev->uri
                    && parent.path == prev->path) {
                    if (parent.kind != prev->kind)
                        return { Status::Conflict, parent.field };
                    continue;
                }
                prev = &parent;
                plan->entries.push_back(
                    { parent.field,
                      make_xmp_container_entry(parent.uri, parent.path,
                                               parent.kind) });
            }
            // Publish each declaration with its first leaf, shortest paths first.
            std::sort(plan->entries.begin(), plan->entries.end(), entry_less);
            return {};
        }

        static void visit_ancestors(View path, const Matched& match,
                                    uint32_t owner, const Layout& layout,
                                    const XmpStructurePath& parsed,
                                    std::vector<Record>* records,
                                    std::vector<Container>* parents) noexcept
        {
            for (uint8_t n = 0; n < parsed.depth; ++n) {
                const auto& segment = parsed.segments[n];
                const bool last     = n + 1U == parsed.depth;
                const bool indexed  = segment.selector_count != 0U;
                const size_t end    = segment.start + segment.size;
                const View base
                    = path.substr(0U,
                                  indexed ? segment.selectors[0].start : end);
                if (indexed && !last) {
                    View member           = parsed.segments[n + 1U].token;
                    const size_t selector = member.find('[');
                    if (selector != View::npos)
                        member = member.substr(0U, selector);
                    records->push_back({ match.uri, base, member,
                                         segment.selectors[0].index, owner });
                }
                if (!match.declared)
                    continue;
                if (!last || match.kind != Kind::None)
                    parents->push_back(
                        { match.uri, base, layout.order[n], owner });
                if (indexed && !last)
                    parents->push_back({ match.uri, path.substr(0U, end),
                                         Kind::Struct, owner });
            }
        }

        static Status finish_path(const Matched& match, uint32_t index,
                                  std::string* path) noexcept
        {
            if (array_kind(match.kind)) {
                char digits[10];
                const auto converted
                    = std::to_chars(digits, digits + sizeof(digits), index);
                if (converted.ec != std::errc {})
                    return Status::LimitExceeded;
                path->push_back('[');
                path->append(digits,
                             static_cast<size_t>(converted.ptr - digits));
                path->push_back(']');
            } else if (match.kind == Kind::LangAlt) {
                path->append("[@xml:lang=");
                path->append(match.language);
                path->push_back(']');
            }
            return path->size() > kLimits.max_path_bytes ? Status::LimitExceeded
                                                         : Status::Ok;
        }

        static bool country_code(View code) noexcept
        {
            if (code.size() != 2U && code.size() != 3U)
                return false;
            for (const char c : code)
                if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z'))
                    return false;
            return true;
        }

        static Status append_u64(uint64_t value, std::string* out) noexcept
        {
            char digits[20];
            const auto converted
                = std::to_chars(digits, digits + sizeof(digits), value);
            if (converted.ec != std::errc {})
                return Status::LimitExceeded;
            out->append(digits, static_cast<size_t>(converted.ptr - digits));
            return Status::Ok;
        }

        static Status gps_coordinate(View value, bool latitude,
                                     std::string* normalized) noexcept
        {
            if (value.find(',') != View::npos) {
                std::array<URational, 3> components {};
                char reference = 0;
                return metadata_gps_coordinate(value, latitude, &components,
                                               &reference)
                           ? Status::Ok
                           : Status::InvalidValue;
            }
            if (value.size() > 128U)
                return Status::LimitExceeded;
            std::array<URational, 3> components {};
            bool negative = false;
            const capture::NumericParseStatus parsed
                = metadata_named_decimal_coordinate(value, latitude,
                                                    &components, &negative);
            if (parsed == capture::NumericParseStatus::OutOfRange)
                return Status::OutOfRange;
            if (parsed != capture::NumericParseStatus::Ok)
                return Status::InvalidValue;

            normalized->clear();
            Status status = append_u64(components[0].numer, normalized);
            if (status != Status::Ok)
                return status;
            normalized->push_back(',');
            status = append_u64(components[1].numer, normalized);
            if (status != Status::Ok)
                return status;
            normalized->push_back(',');
            const URational seconds = components[2];
            if (seconds.denom == 0U)
                return Status::OutOfRange;
            const uint64_t whole = seconds.numer / seconds.denom;
            uint64_t remainder   = seconds.numer % seconds.denom;
            status               = append_u64(whole, normalized);
            if (status != Status::Ok)
                return status;
            if (remainder != 0U) {
                normalized->push_back('.');
                uint32_t digits = 0U;
                while (remainder != 0U && digits < 18U) {
                    remainder *= 10U;
                    const uint64_t digit = remainder / seconds.denom;
                    remainder %= seconds.denom;
                    normalized->push_back(static_cast<char>('0' + digit));
                    ++digits;
                }
                if (remainder != 0U)
                    return Status::OutOfRange;
            }
            normalized->push_back(latitude ? (negative ? 'S' : 'N')
                                           : (negative ? 'W' : 'E'));

            std::array<URational, 3> reparsed {};
            char reference = 0;
            if (!metadata_gps_coordinate(*normalized, latitude, &reparsed,
                                         &reference)
                || reference
                       != (latitude ? (negative ? 'S' : 'N')
                                    : (negative ? 'W' : 'E')))
                return Status::OutOfRange;
            for (size_t i = 0U; i < components.size(); ++i) {
                if (static_cast<uint64_t>(components[i].numer)
                        * reparsed[i].denom
                    != static_cast<uint64_t>(reparsed[i].numer)
                           * components[i].denom)
                    return Status::OutOfRange;
            }
            return Status::Ok;
        }

        static Status gps_altitude(View value, std::string* normalized) noexcept
        {
            if (value.empty() || value.front() == '+' || value.front() == '-'
                || value.find_first_of("eE") != View::npos)
                return Status::InvalidValue;
            capture::ExactRatio altitude;
            const capture::NumericParseStatus parsed
                = capture::parse_exact_ratio(value, false, &altitude);
            if (parsed == capture::NumericParseStatus::OutOfRange)
                return Status::OutOfRange;
            if (parsed != capture::NumericParseStatus::Ok)
                return Status::InvalidValue;
            if (altitude.numerator > UINT32_MAX
                || altitude.denominator > UINT32_MAX)
                return Status::OutOfRange;
            const auto status = append_u64(altitude.numerator, normalized);
            if (status != Status::Ok)
                return status;
            normalized->push_back('/');
            return append_u64(altitude.denominator, normalized);
        }

        static bool plus_telephone_type(View value) noexcept
        {
            constexpr View prefix = "http://ns.useplus.org/ldf/vocab/";
            if (!value.starts_with(prefix))
                return false;
            value.remove_prefix(prefix.size());
            return value == "work" || value == "home" || value == "cell"
                   || value == "fax" || value == "pager";
        }

        static Status typed_xmp_value(const Matched& match, View value,
                                      std::string* normalized) noexcept
        {
            if (match.declared)
                return Status::Ok;
            if (match.uri == kNamedIptcExt) {
                if (match.type == "degrees")
                    return gps_coordinate(value,
                                          match.name.ends_with(
                                              "/exif:GPSLatitude"),
                                          normalized);
                if (match.type == "metres")
                    return gps_altitude(value, normalized);
                if (match.type == "reference" && value != "0" && value != "1")
                    return Status::InvalidValue;
            } else if (match.uri == kNamedPlus
                       && (match.name
                               == "XMP-plus:Licensor[]/LicensorTelephoneType1"
                           || match.name
                                  == "XMP-plus:Licensor[]/LicensorTelephoneType2")
                       && !plus_telephone_type(value)) {
                return Status::InvalidValue;
            }
            return Status::Ok;
        }

        struct Occurrence final {
            View name;
            View language;
        };

        static bool
        reserved_namespace(const XmpNamespacePrefix& binding) noexcept
        {
            if (binding.uri == kNamedMwg || binding.uri == kNamedArea
                || binding.prefix.starts_with("nsu_")
                || xmp_prefix_shadows_standard(binding.prefix))
                return true;
            for (View reserved : { "iptcCore", "iptcExt", "mwg-rs", "stArea" })
                if (xmp_prefix_equal_ignore_case(reserved, binding.prefix))
                    return true;
            return false;
        }

    }  // namespace

    MetadataNamedStatus
    validate_named_xmp_options(const MetadataNamedOptions& options,
                               uint64_t* remaining) noexcept
    {
        const auto groups = options.xmp_namespaces;
        const auto fields = options.xmp_fields;
        if (groups.size() > kMaxXmpNamespacePrefixes
            || fields.size() > kMetadataCreationMaxFields)
            return Status::LimitExceeded;
        for (const auto& group : groups) {
            if (group.prefix.size() > kMaxXmpNamespacePrefixBytes
                || group.uri.size() > kMaxXmpNamespaceUriBytes
                || group.prefix.size() + group.uri.size() > *remaining)
                return Status::LimitExceeded;
            *remaining -= group.prefix.size() + group.uri.size();
        }
        for (const auto& field : fields) {
            if (field.name.size() > kMetadataNamedMaxNameBytes
                || field.name.size() > *remaining)
                return Status::LimitExceeded;
            *remaining -= field.name.size();
        }
        if (validate_xmp_namespace_prefixes(groups))
            return Status::InvalidOptions;
        for (size_t i = 0; i < groups.size(); ++i) {
            if (reserved_namespace(groups[i]))
                return Status::InvalidOptions;
            for (size_t j = 0; j < i; ++j)
                if (xmp_prefix_equal_ignore_case(groups[i].prefix,
                                                 groups[j].prefix))
                    return Status::InvalidOptions;
        }
        for (size_t i = 0; i < fields.size(); ++i) {
            const auto& item = fields[i];
            if (!valid_declaration(options, item))
                return Status::InvalidOptions;
            for (size_t j = 0; j < i; ++j) {
                const auto& other = fields[j];
                if (item.name == other.name
                    || (item.kind == Kind::LangAlt
                        && language_suffix(other.name, item.name))
                    || (other.kind == Kind::LangAlt
                        && language_suffix(item.name, other.name)))
                    return Status::InvalidOptions;
            }
        }
        return Status::Ok;
    }

    MetadataNamedResult
    plan_named_xmp(std::span<const MetadataAssignment> fields,
                   std::span<const uint32_t> selected,
                   const MetadataNamedOptions& options,
                   NamedXmpPlan* plan) noexcept
    {
        plan->paths.resize(selected.size());
        plan->entries.reserve(selected.size());
        std::vector<Record> records;
        std::vector<Container> parents;
        std::vector<Occurrence> seen;
        seen.reserve(selected.size());
        for (size_t i = 0; i < selected.size(); ++i) {
            const uint32_t owner = selected[i];
            const auto field     = fields[owner];
            Pattern pattern;
            Status status = match_pattern(field.name, &pattern);
            if (status != Status::Ok)
                return { status, owner };
            Matched match;
            status = lookup(options, pattern.name, &match);
            if (status != Status::Ok)
                return { status, owner };
            // IPTC LocationCreated is encoded as a Bag with at most one item.
            if (match.name.starts_with("XMP-iptcExt:LocationCreated[]/")
                && pattern.indices[0] != "1")
                return { Status::OutOfRange, owner };
            if (field.value.empty()
                || !metadata_logical_text_is_valid(field.value)
                || (match.type == "uri" && !named_absolute_uri(field.value))
                || (match.type == "country_code" && !country_code(field.value)))
                return { Status::InvalidValue, owner };
            std::string normalized;
            const Status typed = typed_xmp_value(match, field.value,
                                                 &normalized);
            if (typed != Status::Ok)
                return { typed, owner };
            View value = field.value;
            if (!normalized.empty()) {
                // Size once, before taking views into owned strings.
                if (plan->normalized_values.empty())
                    plan->normalized_values.resize(selected.size());
                plan->normalized_values[i] = std::move(normalized);
                value                      = plan->normalized_values[i];
            }
            if (match.type == "xmp_date") {
                xmp_datetime::ParsedXmpDateTime parsed;
                if (!xmp_datetime::parse_xmp_datetime(field.value, &parsed,
                                                      true))
                    return { Status::InvalidValue, owner };
            }
            const View base = field.name.substr(
                0U,
                field.name.size() - (pattern.name.size() - match.name.size()));
            uint32_t ordinal = 1U;
            for (const auto& prior : seen) {
                if (prior.name != base)
                    continue;
                if (array_kind(match.kind))
                    ++ordinal;
                else if (match.kind != Kind::LangAlt
                         || xmp_structure_language_equal(match.language,
                                                         prior.language))
                    return { Status::Duplicate, owner };
            }
            if (match.kind == Kind::LangAlt
                && pattern.name.size() != match.name.size()
                && !xmp_structure_language_is_default(match.language))
                match.language = field.name.substr(base.size() + 1U);
            seen.push_back({ base, match.language });
            std::string& path = plan->paths[i];
            Layout layout;
            if (!build_path(options, match, &pattern, &path, &layout))
                return { Status::InvalidValue, owner };
            status = finish_path(match, ordinal, &path);
            if (status != Status::Ok)
                return { status, owner };
            XmpStructurePath parsed;
            if (!xmp_structure_parse_path(path, kLimits.max_depth,
                                          kLimits.max_array_index, &parsed)
                || parsed.depth != layout.components)
                return { Status::InvalidValue, owner };
            visit_ancestors(path, match, owner, layout, parsed, &records,
                            &parents);
            plan->entries.push_back(
                { owner,
                  { make_xmp_property_key_view(match.uri, path),
                    make_value_view_text(value, TextEncoding::Utf8) } });
        }
        const auto limited = check_record_limits(records);
        if (!limited.ok())
            return limited;
        const auto ordered = check_record_order(&records);
        if (!ordered.ok())
            return ordered;
        const auto complete = check_record_requirements(records);
        if (!complete.ok())
            return complete;
        const auto region = validate_named_regions(fields, selected,
                                                   &plan->bounds);
        if (!region.ok())
            return region;
        return add_containers(&parents, plan);
    }

}  // namespace detail
}  // namespace openmeta
