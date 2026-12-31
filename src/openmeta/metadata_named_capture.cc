// SPDX-License-Identifier: Apache-2.0

#include "metadata_named_capture_internal.h"

#include "openmeta/metadata_translation.h"

#include "metadata_encoding_fields_internal.h"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace openmeta::detail {
namespace {

    using Status = MetadataNamedStatus;

    constexpr std::string_view kExifNs     = "http://ns.adobe.com/exif/1.0/";
    constexpr std::string_view kCipaNs     = "http://cipa.jp/exif/1.0/";
    constexpr std::string_view kExifPrefix = "ExifIFD:";

    struct SourceProperty final {
        std::string_view schema_ns;
        std::string path;
        std::string text;
        std::array<uint16_t, 2> short_pair {};
        bool has_short_pair = false;
    };

    struct RequestedOutput final {
        uint16_t tag   = 0U;
        uint32_t field = kInvalidMetadataCreationFieldIndex;
    };

    static void request_output(std::vector<RequestedOutput>* requested,
                               uint16_t tag, uint32_t field)
    {
        for (const RequestedOutput& prior : *requested)
            if (prior.tag == tag)
                return;
        requested->push_back({ tag, field });
    }

    static MetadataNamedResult
    failure(Status status,
            uint32_t field = kInvalidMetadataCreationFieldIndex) noexcept
    {
        MetadataNamedResult result;
        result.status       = status;
        result.failed_field = field;
        return result;
    }

    static const MetadataNamedTag* find_descriptor(std::string_view name,
                                                   size_t* index) noexcept
    {
        for (size_t i = 0U; i < std::size(kNamedCaptureTags); ++i) {
            const MetadataNamedTag& descriptor = kNamedCaptureTags[i];
            if (name == descriptor.name
                || (!descriptor.alias.empty() && name == descriptor.alias)) {
                if (index)
                    *index = i;
                return &descriptor;
            }
        }
        return nullptr;
    }

    static bool parse_u16(std::string_view text, uint16_t* out) noexcept
    {
        if (text.empty())
            return false;
        uint32_t value    = 0U;
        const auto parsed = std::from_chars(text.data(),
                                            text.data() + text.size(), value);
        if (parsed.ec != std::errc {} || parsed.ptr != text.data() + text.size()
            || value > UINT16_MAX)
            return false;
        *out = static_cast<uint16_t>(value);
        return true;
    }

    static bool parse_composite_count(std::string_view text,
                                      std::array<uint16_t, 2>* out) noexcept
    {
        const size_t space = text.find(' ');
        if (space == std::string_view::npos || space == 0U
            || space + 1U == text.size()
            || text.find(' ', space + 1U) != std::string_view::npos)
            return false;
        return parse_u16(text.substr(0U, space), &(*out)[0])
               && parse_u16(text.substr(space + 1U), &(*out)[1]);
    }

    static bool normalize_composite_code(std::string_view text,
                                         std::string* out) noexcept
    {
        uint16_t number = 0U;
        if (parse_u16(text, &number)) {
            if (number > 3U)
                return false;
            *out = std::to_string(number);
            return true;
        }
        for (const MetadataNamedChoice& choice : kNamedCompositeImageChoices) {
            if (text == choice.label) {
                *out = std::to_string(choice.value);
                return true;
            }
        }
        return false;
    }

    static void append_index(std::string* path, uint32_t index)
    {
        path->push_back('[');
        *path += std::to_string(index);
        path->push_back(']');
    }

    static void add_text_property(std::vector<SourceProperty>* properties,
                                  std::string_view schema_ns,
                                  std::string_view path, std::string_view text)
    {
        SourceProperty property;
        property.schema_ns = schema_ns;
        property.path.assign(path);
        property.text.assign(text);
        properties->push_back(std::move(property));
    }

    static const Entry* find_native(const MetaStore& store,
                                    uint16_t tag) noexcept
    {
        const Entry* found = nullptr;
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::ExifTag
                || entry.key.data.exif_tag.tag != tag
                || any(entry.flags, EntryFlags::Deleted))
                continue;
            if (found)
                return nullptr;
            found = &entry;
        }
        return found;
    }

    static Status named_status(MetadataCaptureTranslationStatus status) noexcept
    {
        using Capture = MetadataCaptureTranslationStatus;
        switch (status) {
        case Capture::Ok: return Status::Ok;
        case Capture::NullOutput: return Status::NullOutput;
        case Capture::ValueOutOfRange: return Status::OutOfRange;
        case Capture::ValueTooLong:
        case Capture::SourceLimitExceeded:
        case Capture::EntryLimitExceeded:
        case Capture::OperationLimitExceeded: return Status::LimitExceeded;
        case Capture::NativeConflict: return Status::Conflict;
        case Capture::UnsupportedSourceShape: return Status::Unsupported;
        case Capture::AmbiguousSource: return Status::Duplicate;
        case Capture::InvalidSourceValue:
        case Capture::InvalidNumericValue:
        case Capture::IncompleteSource:
        case Capture::InvalidOptions:
        case Capture::SourceNotFinalized: return Status::InvalidValue;
        case Capture::InternalError: return Status::ValidationFailed;
        }
        return Status::ValidationFailed;
    }

    static uint32_t
    failed_source_field(const MetadataCaptureTranslationResult& result,
                        std::span<const uint32_t> selected,
                        uint32_t fallback) noexcept
    {
        if (result.failed_source_entry < selected.size())
            return selected[result.failed_source_entry];
        return fallback;
    }

    static uint32_t
    mapping_fallback_field(const std::vector<RequestedOutput>& requested,
                           MetadataCaptureTranslationMapping mapping) noexcept
    {
        uint16_t tag = 0U;
        switch (mapping) {
        case MetadataCaptureTranslationMapping::XmpCompositeImage:
            for (const RequestedOutput& output : requested)
                if (output.tag == 0xa460U || output.tag == 0xa461U
                    || output.tag == 0xa462U)
                    return output.field;
            return kInvalidMetadataCreationFieldIndex;
        case MetadataCaptureTranslationMapping::XmpOecf: tag = 0x8828U; break;
        case MetadataCaptureTranslationMapping::XmpSpatialFrequencyResponse:
            tag = 0xa20cU;
            break;
        case MetadataCaptureTranslationMapping::XmpDeviceSettingDescription:
            tag = 0xa40bU;
            break;
        default: return kInvalidMetadataCreationFieldIndex;
        }
        for (const RequestedOutput& output : requested)
            if (output.tag == tag)
                return output.field;
        return kInvalidMetadataCreationFieldIndex;
    }

    static bool append_native(NamedCapturePlan* plan, size_t output_index,
                              const MetaStore& source, uint16_t tag,
                              uint32_t field)
    {
        const Entry* native = find_native(source, tag);
        if (!native)
            return false;
        MetadataAuthoringEntry authored;
        authored.key              = make_exif_tag_key_view("exififd", tag);
        authored.wire_type.family = WireFamily::Tiff;
        authored.wire_type.code   = 7U;
        if (tag == 0xa460U) {
            if (native->value.kind != MetaValueKind::Scalar
                || native->value.elem_type != MetaElementType::U16
                || native->value.count != 1U
                || native->value.data.u64 > UINT16_MAX)
                return false;
            authored.value = make_value_view_u16(
                static_cast<uint16_t>(native->value.data.u64));
            authored.wire_type.code = 3U;
            authored.wire_count     = 1U;
        } else if (tag == 0xa461U) {
            if (native->value.kind != MetaValueKind::Array
                || native->value.elem_type != MetaElementType::U16
                || native->value.count != 2U)
                return false;
            const auto raw = source.arena().span(native->value.data.span);
            if (raw.size() != 2U * sizeof(uint16_t))
                return false;
            auto& owned = plan->payloads[output_index];
            owned.assign(raw.begin(), raw.end());
            authored.value = make_value_view_array(MetaElementType::U16, owned,
                                                   2U);
            authored.wire_type.code = 3U;
            authored.wire_count     = 2U;
        } else {
            if (native->value.kind != MetaValueKind::Bytes
                || native->value.elem_type != MetaElementType::U8
                || native->value.count != native->value.data.span.size)
                return false;
            const auto raw = source.arena().span(native->value.data.span);
            if (raw.size() != native->value.count)
                return false;
            auto& owned = plan->payloads[output_index];
            owned.assign(raw.begin(), raw.end());
            authored.value      = make_value_view_bytes(owned);
            authored.wire_count = native->value.count;
        }
        plan->entries.push_back({ field, authored });
        return true;
    }

}  // namespace

MetadataNamedResult
plan_named_capture(std::span<const MetadataAssignment> fields,
                   std::span<const uint32_t> selected,
                   NamedCapturePlan* plan) noexcept
{
    if (!plan)
        return failure(Status::NullOutput);
    NamedCapturePlan candidate;
    candidate.entries.reserve(6U);
    if (selected.size() > kMetadataCreationMaxFields)
        return failure(Status::LimitExceeded);

    std::vector<SourceProperty> properties;
    properties.reserve(selected.size());
    std::array<uint32_t, std::size(kNamedCaptureTags)> repeat_counts {};
    std::array<bool, std::size(kNamedCaptureTags)> singleton_seen {};
    std::vector<RequestedOutput> requested;
    requested.reserve(6U);
    uint64_t total_text_bytes = 0U;

    for (const uint32_t owner : selected) {
        if (owner >= fields.size())
            return failure(Status::InvalidValue, owner);
        const MetadataAssignment& assignment = fields[owner];
        size_t descriptor_index              = 0U;
        const MetadataNamedTag* descriptor   = find_descriptor(assignment.name,
                                                               &descriptor_index);
        if (!descriptor)
            return failure(Status::UnknownName, owner);
        const uint16_t native_tag = named_capture_tag(descriptor->name);
        if (!native_tag)
            return failure(Status::UnknownName, owner);
        const bool repeatable = descriptor->repeatable;
        if (!repeatable) {
            if (singleton_seen[descriptor_index])
                return failure(Status::Duplicate, owner);
            singleton_seen[descriptor_index] = true;
        }

        const size_t max_property_bytes
            = composite_tag(native_tag)
                  ? kMetadataCaptureTranslationMaxTextBytesPerProperty
                  : kMetadataStructuredCaptureTranslationMaxTextBytesPerProperty;
        if (assignment.value.size() > max_property_bytes
            || assignment.value.size() > kMetadataCreationMaxTextBytesPerField
            || assignment.value.size() > kMetadataCreationMaxTotalTextBytes
            || total_text_bytes > kMetadataCreationMaxTotalTextBytes
                                      - assignment.value.size())
            return failure(Status::LimitExceeded, owner);
        total_text_bytes += assignment.value.size();

        request_output(&requested, native_tag, owner);

        const std::string_view canonical_path = descriptor->name.substr(
            kExifPrefix.size());
        if (native_tag == 0xa460U) {
            std::string normalized;
            if (!normalize_composite_code(assignment.value, &normalized))
                return failure(Status::InvalidValue, owner);
            add_text_property(&properties, kCipaNs, "CompositeImage",
                              normalized);
        } else if (native_tag == 0xa461U) {
            SourceProperty property;
            property.schema_ns = kCipaNs;
            property.path      = "SourceImageNumberOfCompositeImage";
            if (!parse_composite_count(assignment.value, &property.short_pair))
                return failure(Status::InvalidValue, owner);
            property.has_short_pair = true;
            properties.push_back(std::move(property));
        } else if (native_tag == 0xa462U && !repeatable) {
            add_text_property(&properties, kCipaNs, canonical_path,
                              assignment.value);
        } else if (repeatable) {
            uint32_t index = ++repeat_counts[descriptor_index];
            const uint32_t limit
                = canonical_path.ends_with("/Names")
                      ? kMetadataStructuredCaptureTranslationMaxColumns
                      : (composite_tag(native_tag)
                             ? kMetadataCompositeTranslationMaxExposureValues
                             : kMetadataStructuredCaptureTranslationMaxValues);
            if (index > limit)
                return failure(Status::LimitExceeded, owner);
            std::string indexed_path(canonical_path);
            append_index(&indexed_path, index);
            add_text_property(&properties,
                              composite_tag(native_tag) ? kCipaNs : kExifNs,
                              indexed_path, assignment.value);
        } else {
            add_text_property(&properties, kExifNs, canonical_path,
                              assignment.value);
        }
    }

    if (properties.size() != selected.size())
        return failure(Status::ValidationFailed);
    std::vector<MetadataAuthoringEntry> authored_sources;
    authored_sources.reserve(properties.size());
    for (const SourceProperty& property : properties) {
        MetadataAuthoringEntry entry;
        entry.key = make_xmp_property_key_view(property.schema_ns,
                                               property.path);
        if (property.has_short_pair) {
            const auto pair
                = std::span<const uint16_t>(property.short_pair.data(), 2U);
            entry.value = make_value_view_array(MetaElementType::U16,
                                                std::as_bytes(pair), 2U);
        } else {
            entry.value = make_value_view_text(property.text,
                                               TextEncoding::Utf8);
        }
        authored_sources.push_back(entry);
    }

    MetaStore input;
    const MetadataAuthoringResult authored
        = create_metadata_store(authored_sources, &input);
    if (!authored.ok()) {
        uint32_t owner = kInvalidMetadataCreationFieldIndex;
        if (authored.failed_entry < selected.size())
            owner = selected[authored.failed_entry];
        return failure(authored.status == MetadataAuthoringStatus::LimitExceeded
                               || authored.status
                                      == MetadataAuthoringStatus::TooManyEntries
                           ? Status::LimitExceeded
                           : Status::InvalidValue,
                       owner);
    }

    MetaStore composite_output;
    bool wants_composite = false;
    for (const RequestedOutput& output : requested)
        wants_composite = wants_composite || output.tag == 0xa460U
                          || output.tag == 0xa461U || output.tag == 0xa462U;
    if (wants_composite) {
        MetadataCompositeTranslationOptions options;
        options.source_mode = MetadataCaptureTranslationSourceMode::All;
        options.conflict_policy
            = MetadataCaptureTranslationConflictPolicy::ReplaceExisting;
        const MetadataCaptureTranslationResult converted
            = translate_xmp_composite_metadata(input, options,
                                               &composite_output);
        if (converted.status != MetadataCaptureTranslationStatus::Ok) {
            return failure(named_status(converted.status),
                           failed_source_field(converted, selected,
                                               mapping_fallback_field(
                                                   requested,
                                                   converted.failed_mapping)));
        }
    }

    MetaStore structured_output;
    bool wants_oecf   = false;
    bool wants_sfr    = false;
    bool wants_device = false;
    for (const RequestedOutput& output : requested) {
        wants_oecf   = wants_oecf || output.tag == 0x8828U;
        wants_sfr    = wants_sfr || output.tag == 0xa20cU;
        wants_device = wants_device || output.tag == 0xa40bU;
    }
    if (wants_oecf || wants_sfr || wants_device) {
        MetadataStructuredCaptureTranslationOptions options;
        options.source_mode = MetadataCaptureTranslationSourceMode::All;
        options.conflict_policy
            = MetadataCaptureTranslationConflictPolicy::ReplaceExisting;
        options.oecf_to_exif                       = wants_oecf;
        options.spatial_frequency_response_to_exif = wants_sfr;
        options.cfa_pattern_to_exif                = false;
        options.device_setting_description_to_exif = wants_device;
        const MetadataCaptureTranslationResult converted
            = translate_xmp_structured_capture_metadata(input, options,
                                                        &structured_output);
        if (converted.status != MetadataCaptureTranslationStatus::Ok) {
            return failure(named_status(converted.status),
                           failed_source_field(converted, selected,
                                               mapping_fallback_field(
                                                   requested,
                                                   converted.failed_mapping)));
        }
    }

    for (size_t i = 0U; i < requested.size(); ++i) {
        const RequestedOutput& output  = requested[i];
        const MetaStore& native_source = (output.tag == 0xa460U
                                          || output.tag == 0xa461U
                                          || output.tag == 0xa462U)
                                             ? composite_output
                                             : structured_output;
        if (!append_native(&candidate, i, native_source, output.tag,
                           output.field))
            return failure(Status::ValidationFailed, output.field);
    }
    *plan = std::move(candidate);
    MetadataNamedResult result;
    result.entries_created = static_cast<uint32_t>(plan->entries.size());
    return result;
}

}  // namespace openmeta::detail
