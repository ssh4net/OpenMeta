// SPDX-License-Identifier: Apache-2.0

#include "openmeta/metadata_authoring.h"

#include "openmeta/meta_edit.h"
#include "openmeta/metadata_editing.h"

#include "exr_attribute_rules_internal.h"
#include "icc_serialize_internal.h"
#include "metadata_logical_field_internal.h"
#include "metadata_validation_options_internal.h"
#include "xmp_structure_internal.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>
#include <span>
#include <utility>

namespace openmeta {
namespace {

    static uint32_t element_width(MetaElementType type) noexcept
    {
        switch (type) {
        case MetaElementType::U8:
        case MetaElementType::I8: return 1U;
        case MetaElementType::U16:
        case MetaElementType::I16: return 2U;
        case MetaElementType::U32:
        case MetaElementType::I32:
        case MetaElementType::F32: return 4U;
        case MetaElementType::U64:
        case MetaElementType::I64:
        case MetaElementType::F64:
        case MetaElementType::URational:
        case MetaElementType::SRational: return 8U;
        }
        return 0U;
    }

    static bool value_view_is_valid(const MetaValueView& value) noexcept
    {
        if (static_cast<uint8_t>(value.kind)
                > static_cast<uint8_t>(MetaValueKind::Text)
            || static_cast<uint8_t>(value.elem_type)
                   > static_cast<uint8_t>(MetaElementType::SRational)
            || static_cast<uint8_t>(value.text_encoding)
                   > static_cast<uint8_t>(TextEncoding::Utf16BE)) {
            return false;
        }
        switch (value.kind) {
        case MetaValueKind::Empty:
            return value.count == 0U && value.payload.empty();
        case MetaValueKind::Scalar:
            return value.count == 1U && value.payload.empty();
        case MetaValueKind::Array: {
            const uint32_t width = element_width(value.elem_type);
            return width != 0U
                   && static_cast<uint64_t>(value.count) * width
                          == value.payload.size();
        }
        case MetaValueKind::Bytes:
        case MetaValueKind::Text: return value.count == value.payload.size();
        }
        return false;
    }

    static bool
    xmp_container_view_is_valid(const MetadataAuthoringEntry& entry) noexcept
    {
        return entry.key.kind != MetaKeyKind::XmpProperty
               || entry.wire_type.family != WireFamily::Other
               || !detail::xmp_structure_wire_code_reserved(
                   entry.wire_type.code)
               || detail::xmp_container_view_shape_is_valid(entry);
    }

    // Store the canonical EXR wire code even when the caller supplies no
    // hint. This lets a native edit take the same reverse path as a decoded
    // attribute. EXR wire counts are byte lengths, including for scalars.
    struct ExrWire final {
        std::string_view type;
        uint16_t code  = 0U;
        uint32_t bytes = 0U;
    };

    static ExrWire exr_wire(const MetaValueView& value) noexcept
    {
        if (value.kind == MetaValueKind::Text)
            return { "string", 20U, value.count };
        if (value.kind != MetaValueKind::Scalar)
            return {};
        switch (value.elem_type) {
        case MetaElementType::F32: return { "float", 9U, 4U };
        case MetaElementType::F64: return { "double", 7U, 8U };
        case MetaElementType::I32: return { "int", 11U, 4U };
        case MetaElementType::SRational: return { "rational", 19U, 8U };
        default: return {};
        }
    }

    static bool
    exr_authoring_value_valid(const MetadataAuthoringEntry& item) noexcept
    {
        if (item.key.kind != MetaKeyKind::ExrAttribute)
            return true;
        const auto& value = item.value;
        const auto wire   = exr_wire(value);
        if (!wire.code)
            return false;
        if (item.wire_type.family == WireFamily::None) {
            if (item.wire_type.code || item.wire_count)
                return false;
        } else if (item.wire_type.family != WireFamily::Other
                   || item.wire_type.code != wire.code
                   || (item.wire_count && item.wire_count != wire.bytes))
            return false;
        const auto name = item.key.data.exr_attribute.name;
        if (value.kind == MetaValueKind::Text) {
            if (value.text_encoding != TextEncoding::Utf8
                && value.text_encoding != TextEncoding::Ascii)
                return false;
            if (value.text_encoding == TextEncoding::Ascii
                && std::any_of(value.payload.begin(), value.payload.end(),
                               [](std::byte b) noexcept {
                                   return b > std::byte { 0x7F };
                               }))
                return false;
            return detail::exr_metadata_payload_allowed(name, wire.type,
                                                        value.payload, false);
        }
        uint64_t bits = 0U;
        switch (value.elem_type) {
        case MetaElementType::F32: bits = value.scalar.f32_bits; break;
        case MetaElementType::F64: bits = value.scalar.f64_bits; break;
        case MetaElementType::I32:
            if (value.scalar.i64 < INT32_MIN || value.scalar.i64 > INT32_MAX)
                return false;
            bits = static_cast<uint32_t>(value.scalar.i64);
            break;
        case MetaElementType::SRational:
            if (value.scalar.sr.denom <= 0)
                return false;
            bits = static_cast<uint32_t>(value.scalar.sr.numer)
                   | (static_cast<uint64_t>(value.scalar.sr.denom) << 32U);
            break;
        default: return false;
        }
        std::array<std::byte, 8> buffer {};
        for (size_t i = 0U; i < wire.bytes; ++i)
            buffer[i] = static_cast<std::byte>((bits >> (8U * i)) & 0xffU);
        return detail::exr_metadata_payload_allowed(
            name, wire.type, std::span(buffer).first(wire.bytes), false);
    }

    static MetadataAuthoringEntry
    canonical_entry(MetadataAuthoringEntry entry) noexcept
    {
        if (entry.key.kind == MetaKeyKind::ExrAttribute) {
            const ExrWire wire = exr_wire(entry.value);
            entry.wire_type    = { WireFamily::Other, wire.code };
            entry.wire_count   = wire.bytes;
        }
        return entry;
    }

    static uint64_t key_bytes(const MetaKeyView& key) noexcept
    {
        switch (key.kind) {
        case MetaKeyKind::ExrAttribute:
            return key.data.exr_attribute.name.size();
        case MetaKeyKind::ExifTag: return key.data.exif_tag.ifd.size();
        case MetaKeyKind::XmpProperty:
            return static_cast<uint64_t>(key.data.xmp_property.schema_ns.size())
                   + key.data.xmp_property.property_path.size();
        case MetaKeyKind::PngText:
            return key.data.png_text.keyword.size()
                   + key.data.png_text.field.size();
        case MetaKeyKind::Comment:
        case MetaKeyKind::IptcDataset:
        case MetaKeyKind::IccHeaderField:
        case MetaKeyKind::IccTag: return 0U;
        default: return std::numeric_limits<uint64_t>::max();
        }
    }

    static bool png_keyword_valid(std::string_view keyword) noexcept
    {
        if (keyword.empty() || keyword.size() > 79U || keyword.back() == ' ')
            return false;
        bool space = true;
        for (const char ch : keyword) {
            const auto c = static_cast<unsigned char>(ch);
            if (c < 32U || (c > 126U && c < 161U) || (space && c == 32U))
                return false;
            space = c == 32U;
        }
        return true;
    }

    static bool native_text_valid(const MetadataAuthoringEntry& item) noexcept
    {
        const auto kind = item.key.kind;
        if (kind != MetaKeyKind::Comment && kind != MetaKeyKind::PngText)
            return true;
        const auto& value = item.value;
        if (value.kind != MetaValueKind::Text || value.payload.empty()
            || (value.text_encoding != TextEncoding::Ascii
                && value.text_encoding != TextEncoding::Utf8)
            || (kind == MetaKeyKind::Comment
                && value.payload.size() > kMetadataJpegCommentMaxBytes))
            return false;
        const std::string_view text(reinterpret_cast<const char*>(
                                        value.payload.data()),
                                    value.payload.size());
        if (value.text_encoding == TextEncoding::Ascii) {
            for (const char ch : text)
                if (static_cast<unsigned char>(ch) > 0x7FU)
                    return false;
        }
        if (kind == MetaKeyKind::PngText
            && item.key.data.png_text.field == "language")
            return detail::xmp_structure_language_valid(text);
        return detail::metadata_logical_text_is_valid(text);
    }

    static bool key_is_valid(const MetaKeyView& key,
                             uint32_t max_key_bytes) noexcept
    {
        switch (key.kind) {
        case MetaKeyKind::Comment: return true;
        case MetaKeyKind::PngText: {
            const auto& png = key.data.png_text;
            return png.keyword.size() <= max_key_bytes
                   && png.field.size() <= max_key_bytes
                   && png_keyword_valid(png.keyword)
                   && (png.field == "text" || png.field == "language"
                       || png.field == "translated_keyword");
        }
        case MetaKeyKind::ExrAttribute:
            return key.data.exr_attribute.name.size() <= max_key_bytes
                   && detail::exr_metadata_name_allowed(
                       key.data.exr_attribute.name);
        case MetaKeyKind::ExifTag:
            return !key.data.exif_tag.ifd.empty()
                   && key.data.exif_tag.ifd.size() <= max_key_bytes;
        case MetaKeyKind::XmpProperty:
            return !key.data.xmp_property.schema_ns.empty()
                   && !key.data.xmp_property.property_path.empty()
                   && key.data.xmp_property.schema_ns.size() <= max_key_bytes
                   && key.data.xmp_property.property_path.size()
                          <= max_key_bytes;
        case MetaKeyKind::IptcDataset:
            return key.data.iptc_dataset.record <= 255U
                   && key.data.iptc_dataset.dataset <= 255U;
        case MetaKeyKind::IccHeaderField:
        case MetaKeyKind::IccTag: return detail::icc_authoring_key_valid(key);
        default: return false;
        }
    }

    static MetaKey copy_key(const MetaKeyView& source,
                            ByteArena* arena) noexcept
    {
        switch (source.kind) {
        case MetaKeyKind::Comment: return make_comment_key();
        case MetaKeyKind::PngText:
            return make_png_text_key(*arena, source.data.png_text.keyword,
                                     source.data.png_text.field);
        case MetaKeyKind::ExrAttribute:
            return make_exr_attribute_key(*arena,
                                          source.data.exr_attribute.part_index,
                                          source.data.exr_attribute.name);
        case MetaKeyKind::ExifTag:
            return make_exif_tag_key(*arena, source.data.exif_tag.ifd,
                                     source.data.exif_tag.tag);
        case MetaKeyKind::XmpProperty:
            return make_xmp_property_key(*arena,
                                         source.data.xmp_property.schema_ns,
                                         source.data.xmp_property.property_path);
        case MetaKeyKind::IptcDataset:
            return make_iptc_dataset_key(source.data.iptc_dataset.record,
                                         source.data.iptc_dataset.dataset);
        case MetaKeyKind::IccHeaderField:
            return make_icc_header_field_key(
                source.data.icc_header_field.offset);
        case MetaKeyKind::IccTag:
            return make_icc_tag_key(source.data.icc_tag.signature);
        default: return MetaKey {};
        }
    }

    static bool copy_value(const MetaValueView& source, ByteArena* arena,
                           MetaValue* output) noexcept
    {
        MetaValue value;
        value.kind          = source.kind;
        value.elem_type     = source.elem_type;
        value.text_encoding = source.text_encoding;
        value.count         = source.count;
        if (source.kind == MetaValueKind::Scalar) {
            value.data = source.scalar;
        } else if (source.kind == MetaValueKind::Array
                   || source.kind == MetaValueKind::Bytes
                   || source.kind == MetaValueKind::Text) {
            value.data.span = arena->append(source.payload);
            if (value.data.span.size != source.payload.size()) {
                return false;
            }
        }
        *output = value;
        return true;
    }

    static MetadataAuthoringResult error(MetadataAuthoringStatus status,
                                         uint32_t failed_entry) noexcept
    {
        MetadataAuthoringResult result;
        result.status       = status;
        result.failed_entry = failed_entry;
        return result;
    }


}  // namespace


MetadataAuthoringResult
create_metadata_store(std::span<const MetadataAuthoringEntry> entries,
                      MetaStore* output,
                      const MetadataAuthoringOptions& options) noexcept
{
    if (!output) {
        return error(MetadataAuthoringStatus::NullOutput,
                     kInvalidMetadataAuthoringEntry);
    }
    if (options.max_entries == 0U || options.max_arena_bytes == 0U
        || options.max_arena_bytes > UINT32_MAX || options.max_value_bytes == 0U
        || options.max_value_bytes > options.max_arena_bytes
        || options.max_key_bytes == 0U
        || static_cast<uint8_t>(options.duplicate_policy)
               > static_cast<uint8_t>(
                   MetadataAuthoringDuplicatePolicy::RejectExactKeys)
        || (!options.validate
            && options.validation.target_profile.profile
                   != MetadataTargetProfile::None)
        || (options.validate
            && !detail::metadata_validation_options_are_valid(
                options.validation))) {
        return error(MetadataAuthoringStatus::InvalidOptions,
                     kInvalidMetadataAuthoringEntry);
    }
    if (entries.size() > options.max_entries
        || entries.size() > std::numeric_limits<uint32_t>::max()) {
        return error(MetadataAuthoringStatus::TooManyEntries,
                     kInvalidMetadataAuthoringEntry);
    }

    uint64_t arena_bytes = 0U;
    for (size_t i = 0U; i < entries.size(); ++i) {
        const MetadataAuthoringEntry& item = entries[i];
        if (item.key.kind != MetaKeyKind::ExifTag
            && item.key.kind != MetaKeyKind::Comment
            && item.key.kind != MetaKeyKind::PngText
            && item.key.kind != MetaKeyKind::ExrAttribute
            && item.key.kind != MetaKeyKind::XmpProperty
            && item.key.kind != MetaKeyKind::IptcDataset
            && item.key.kind != MetaKeyKind::IccHeaderField
            && item.key.kind != MetaKeyKind::IccTag) {
            return error(MetadataAuthoringStatus::UnsupportedKeyKind,
                         static_cast<uint32_t>(i));
        }
        if (!key_is_valid(item.key, options.max_key_bytes)) {
            return error(MetadataAuthoringStatus::InvalidKey,
                         static_cast<uint32_t>(i));
        }
        if (!value_view_is_valid(item.value)
            || !xmp_container_view_is_valid(item)
            || item.value.payload.size() > options.max_value_bytes
            || !native_text_valid(item) || !exr_authoring_value_valid(item)
            || ((item.key.kind == MetaKeyKind::IccHeaderField
                 || item.key.kind == MetaKeyKind::IccTag)
                && !detail::icc_authoring_value_valid(item.key, item.value))) {
            return error(MetadataAuthoringStatus::InvalidValue,
                         static_cast<uint32_t>(i));
        }
        const uint64_t add = key_bytes(item.key) + item.value.payload.size();
        if (add > options.max_arena_bytes - arena_bytes) {
            return error(MetadataAuthoringStatus::LimitExceeded,
                         static_cast<uint32_t>(i));
        }
        arena_bytes += add;
    }

    MetaStore candidate;
    candidate.constrain_resources(options.max_entries, options.max_arena_bytes);
    candidate.reserve(entries.empty() ? 0U : 1U,
                      static_cast<uint32_t>(entries.size()),
                      static_cast<size_t>(arena_bytes));
    BlockId block = kInvalidBlockId;
    if (!entries.empty()) {
        block = candidate.add_block(options.block);
        if (block == kInvalidBlockId) {
            return error(MetadataAuthoringStatus::LimitExceeded, 0U);
        }
    }

    for (size_t i = 0U; i < entries.size(); ++i) {
        const MetadataAuthoringEntry item = canonical_entry(entries[i]);
        Entry entry;
        entry.key = copy_key(item.key, &candidate.arena());
        if (!copy_value(item.value, &candidate.arena(), &entry.value)
            || candidate.resource_limit_exceeded()) {
            return error(MetadataAuthoringStatus::LimitExceeded,
                         static_cast<uint32_t>(i));
        }
        entry.origin.block          = block;
        entry.origin.order_in_block = static_cast<uint32_t>(i);
        entry.origin.wire_type      = item.wire_type;
        entry.origin.wire_count     = item.wire_count;
        entry.flags                 = EntryFlags::Dirty;
        if (candidate.add_entry(entry) == kInvalidEntryId) {
            return error(MetadataAuthoringStatus::LimitExceeded,
                         static_cast<uint32_t>(i));
        }
    }
    candidate.finalize();

    if (options.duplicate_policy
        == MetadataAuthoringDuplicatePolicy::RejectExactKeys) {
        for (size_t i = 0U; i < entries.size(); ++i) {
            if (candidate.find_all(entries[i].key).size() > 1U) {
                return error(MetadataAuthoringStatus::DuplicateKey,
                             static_cast<uint32_t>(i));
            }
        }
    }

    MetadataAuthoringResult result;
    if (options.validate) {
        MetadataValidationOptions validation = options.validation;
        validation.require_finalized         = true;
        validation.max_key_bytes   = std::min(validation.max_key_bytes,
                                              options.max_key_bytes);
        validation.max_entries     = std::min(validation.max_entries,
                                              options.max_entries);
        validation.max_arena_bytes = std::min(validation.max_arena_bytes,
                                              options.max_arena_bytes);
        validation.max_value_bytes = std::min(validation.max_value_bytes,
                                              options.max_value_bytes);
        const MetadataValidationResult validated = validate_store(candidate,
                                                                  validation);
        if (!validated.ok()) {
            result.status = MetadataAuthoringStatus::ValidationFailed;
            for (const MetadataValidationIssue& issue : validated.issues) {
                if (issue.severity == ValidateIssueSeverity::Error) {
                    result.validation_issue = issue.code;
                    result.failed_entry     = issue.entry;
                    if (issue.code
                        == MetadataValidationIssueCode::XmpStructureLimitExceeded)
                        result.status = MetadataAuthoringStatus::LimitExceeded;
                    break;
                }
            }
            return result;
        }
    }

    result.entries_created = static_cast<uint32_t>(entries.size());
    *output                = std::move(candidate);
    return result;
}


const char*
metadata_authoring_status_name(MetadataAuthoringStatus status) noexcept
{
    switch (status) {
    case MetadataAuthoringStatus::Ok: return "ok";
    case MetadataAuthoringStatus::NullOutput: return "null_output";
    case MetadataAuthoringStatus::InvalidOptions: return "invalid_options";
    case MetadataAuthoringStatus::TooManyEntries: return "too_many_entries";
    case MetadataAuthoringStatus::UnsupportedKeyKind:
        return "unsupported_key_kind";
    case MetadataAuthoringStatus::InvalidKey: return "invalid_key";
    case MetadataAuthoringStatus::InvalidValue: return "invalid_value";
    case MetadataAuthoringStatus::LimitExceeded: return "limit_exceeded";
    case MetadataAuthoringStatus::DuplicateKey: return "duplicate_key";
    case MetadataAuthoringStatus::ValidationFailed: return "validation_failed";
    }
    return "unknown";
}


namespace {

    struct TypedEditingKey final {
        MetaKey key;
        std::vector<EntryId> active;
    };

    static MetadataTypedEditingResult typed_edit_error(
        MetadataTypedEditingStatus status,
        uint32_t operation = kInvalidMetadataEditingOperationIndex) noexcept
    {
        MetadataTypedEditingResult result;
        result.status                 = status;
        result.failed_operation_index = operation;
        return result;
    }

    static MetadataTypedEditingResult
    typed_edit_validation_error(const MetadataValidationResult& validation,
                                uint32_t operation) noexcept
    {
        MetadataTypedEditingResult result
            = typed_edit_error(MetadataTypedEditingStatus::ValidationFailed,
                               operation);
        for (const MetadataValidationIssue& issue : validation.issues) {
            if (issue.severity == ValidateIssueSeverity::Error
                || validation.error_count == 0U) {
                result.validation_issue = issue.code;
                result.failed_entry     = issue.entry;
                if (issue.code
                    == MetadataValidationIssueCode::XmpStructureLimitExceeded)
                    result.status = MetadataTypedEditingStatus::LimitExceeded;
                break;
            }
        }
        return result;
    }

}  // namespace

MetadataTypedEditingResult
edit_metadata_typed(const MetaStore& base,
                    std::span<const MetadataTypedEditingOperation> operations,
                    MetaStore* output,
                    const MetadataTypedEditingOptions& options) noexcept
{
    using Status = MetadataTypedEditingStatus;
    if (!output)
        return typed_edit_error(Status::NullOutput);
    if (!base.is_finalized())
        return typed_edit_error(Status::BaseNotFinalized);
    if (options.max_operations == 0U
        || options.max_operations > kMetadataTypedEditingMaxOperations
        || options.max_entries == 0U || options.max_entries >= kInvalidEntryId
        || options.max_key_bytes == 0U || options.max_arena_bytes == 0U
        || options.max_arena_bytes > UINT32_MAX || options.max_value_bytes == 0U
        || options.max_value_bytes > options.max_arena_bytes
        || options.max_request_bytes == 0U
        || options.max_request_bytes > UINT32_MAX
        || static_cast<uint8_t>(options.add_policy)
               > static_cast<uint8_t>(MetadataTypedEditingAddPolicy::Append)
        || !detail::metadata_validation_options_are_valid(options.validation))
        return typed_edit_error(Status::InvalidOptions);
    if (operations.size() > options.max_operations)
        return typed_edit_error(Status::TooManyOperations);
    if (base.entries().size() > options.max_entries
        || base.arena().bytes().size() > options.max_arena_bytes
        || base.resource_limit_exceeded())
        return typed_edit_error(Status::LimitExceeded);

    std::vector<MetadataAuthoringEntry> supplied_entries;
    std::vector<uint32_t> supplied_operations;
    supplied_entries.reserve(operations.size());
    supplied_operations.reserve(operations.size());
    uint64_t request_bytes = 0U;
    for (uint32_t i = 0U; i < operations.size(); ++i) {
        const MetadataTypedEditingOperation& operation = operations[i];
        if (static_cast<uint8_t>(operation.kind)
            > static_cast<uint8_t>(MetadataEditingOperationKind::Remove))
            return typed_edit_error(Status::InvalidOperation, i);
        const MetadataAuthoringEntry& entry = operation.entry;
        if (entry.key.kind != MetaKeyKind::ExifTag
            && entry.key.kind != MetaKeyKind::ExrAttribute
            && entry.key.kind != MetaKeyKind::XmpProperty
            && entry.key.kind != MetaKeyKind::IptcDataset
            && entry.key.kind != MetaKeyKind::IccHeaderField
            && entry.key.kind != MetaKeyKind::IccTag)
            return typed_edit_error(Status::UnsupportedKeyKind, i);
        if (!key_is_valid(entry.key, options.max_key_bytes))
            return typed_edit_error(Status::InvalidKey, i);
        uint64_t bytes = key_bytes(entry.key);
        if (operation.kind != MetadataEditingOperationKind::Remove) {
            if (!value_view_is_valid(entry.value)
                || !xmp_container_view_is_valid(entry)
                || entry.value.payload.size() > options.max_value_bytes
                || !exr_authoring_value_valid(entry)
                || ((entry.key.kind == MetaKeyKind::IccHeaderField
                     || entry.key.kind == MetaKeyKind::IccTag)
                    && !detail::icc_authoring_value_valid(entry.key,
                                                          entry.value)))
                return typed_edit_error(Status::InvalidValue, i);
            bytes += entry.value.payload.size();
            supplied_entries.push_back(entry);
            supplied_operations.push_back(i);
        }
        if (bytes > options.max_request_bytes - request_bytes)
            return typed_edit_error(Status::LimitExceeded, i);
        request_bytes += bytes;
    }

    MetadataAuthoringOptions supplied_options;
    supplied_options.max_entries     = options.max_operations;
    supplied_options.max_key_bytes   = options.max_key_bytes;
    supplied_options.max_arena_bytes = options.max_request_bytes;
    supplied_options.max_value_bytes = std::min(options.max_value_bytes,
                                                options.max_request_bytes);
    supplied_options.validate        = false;
    MetaStore supplied;
    const MetadataAuthoringResult authored
        = create_metadata_store(supplied_entries, &supplied, supplied_options);
    if (!authored.ok()) {
        const uint32_t operation
            = authored.failed_entry < supplied_operations.size()
                  ? supplied_operations[authored.failed_entry]
                  : kInvalidMetadataEditingOperationIndex;
        return typed_edit_error(Status::LimitExceeded, operation);
    }
    MetadataValidationOptions validation = options.validation;
    validation.require_finalized         = true;
    validation.max_key_bytes             = std::min(validation.max_key_bytes,
                                                    options.max_key_bytes);
    validation.max_entries               = std::min(validation.max_entries,
                                                    options.max_entries);
    validation.max_arena_bytes           = std::min(validation.max_arena_bytes,
                                                    options.max_arena_bytes);
    validation.max_value_bytes           = std::min(validation.max_value_bytes,
                                                    options.max_value_bytes);
    // Scratch input contains every supplied value, including repeated Set
    // operations. Its bounded preparation size is independent of output size.
    MetadataValidationOptions supplied_validation = validation;
    supplied_validation.max_entries               = options.max_operations;
    supplied_validation.max_arena_bytes           = options.max_request_bytes;
    supplied_validation.max_value_bytes = std::min(validation.max_value_bytes,
                                                   options.max_request_bytes);
    for (EntryId id = 0U; id < supplied.entries().size(); ++id) {
        const MetadataValidationResult checked
            = validate_entry(supplied, id, supplied_validation);
        if (!checked.ok()) {
            MetadataTypedEditingResult result
                = typed_edit_validation_error(checked, supplied_operations[id]);
            result.failed_entry = kInvalidEntryId;
            return result;
        }
    }

    MetaEdit edit;
    edit.reserve_ops(options.max_operations);
    edit.arena().constrain_max_size(options.max_request_bytes);
    edit.arena().reserve(static_cast<size_t>(request_bytes));
    std::vector<TypedEditingKey> keys;
    keys.reserve(operations.size());
    const size_t base_size = base.entries().size();
    std::vector<uint32_t> last_writer(base_size,
                                      kInvalidMetadataEditingOperationIndex);
    last_writer.reserve(std::min(static_cast<size_t>(options.max_entries),
                                 base_size + operations.size()));
    MetadataTypedEditingResult result;
    uint64_t output_bytes = base.arena().bytes().size();
    for (uint32_t i = 0U; i < operations.size(); ++i) {
        const MetadataTypedEditingOperation& operation = operations[i];
        size_t key_index                               = 0U;
        for (; key_index < keys.size(); ++key_index) {
            if (compare_key_view(edit.arena(), operation.entry.key,
                                 keys[key_index].key)
                == 0)
                break;
        }
        if (key_index == keys.size()) {
            TypedEditingKey state;
            state.key = copy_key(operation.entry.key, &edit.arena());
            if (edit.arena().limit_exceeded())
                return typed_edit_error(Status::LimitExceeded, i);
            const std::span<const EntryId> matches = base.find_all(
                operation.entry.key);
            state.active.assign(matches.begin(), matches.end());
            keys.push_back(std::move(state));
        }
        TypedEditingKey& state = keys[key_index];
        const bool adding = operation.kind == MetadataEditingOperationKind::Add;
        const bool removing = operation.kind
                              == MetadataEditingOperationKind::Remove;
        const bool all = operation.occurrence == kMetadataEditingAllOccurrences;
        uint32_t occurrence = operation.occurrence;
        if (adding) {
            if (occurrence != kMetadataTypedEditingUniqueOccurrence)
                return typed_edit_error(Status::InvalidOccurrence, i);
            if (!state.active.empty()
                && options.add_policy
                       == MetadataTypedEditingAddPolicy::FailIfPresent)
                return typed_edit_error(Status::TargetAlreadyExists, i);
        } else {
            if (all && !removing)
                return typed_edit_error(Status::InvalidOccurrence, i);
            if (state.active.empty())
                return typed_edit_error(Status::TargetNotFound, i);
            if (occurrence == kMetadataTypedEditingUniqueOccurrence) {
                if (state.active.size() != 1U)
                    return typed_edit_error(Status::AmbiguousTarget, i);
                occurrence = 0U;
            }
            if (!all && occurrence >= state.active.size())
                return typed_edit_error(Status::InvalidOccurrence, i);
        }
        const size_t needed = removing && all ? state.active.size() : 1U;
        if (needed > options.max_operations - edit.ops().size())
            return typed_edit_error(Status::LimitExceeded, i);
        if (removing) {
            if (all) {
                for (EntryId id : state.active) {
                    edit.tombstone(id);
                    last_writer[id] = i;
                }
                result.entries_removed += static_cast<uint32_t>(
                    state.active.size());
                state.active.clear();
            } else {
                const EntryId id = state.active[occurrence];
                edit.tombstone(id);
                last_writer[id] = i;
                state.active.erase(state.active.begin() + occurrence);
                ++result.entries_removed;
            }
            continue;
        }
        const auto authored_entry = canonical_entry(operation.entry);
        const uint64_t bytes = operation.entry.value.payload.size()
                               + (adding ? key_bytes(operation.entry.key) : 0U);
        if (bytes > options.max_arena_bytes - output_bytes)
            return typed_edit_error(Status::LimitExceeded, i);
        output_bytes += bytes;
        MetaValue value;
        if (!copy_value(operation.entry.value, &edit.arena(), &value)
            || edit.arena().limit_exceeded())
            return typed_edit_error(Status::LimitExceeded, i);
        if (adding) {
            if (last_writer.size() >= options.max_entries)
                return typed_edit_error(Status::LimitExceeded, i);
            Entry entry;
            entry.key                   = state.key;
            entry.value                 = value;
            entry.origin.order_in_block = static_cast<uint32_t>(
                last_writer.size());
            entry.origin.wire_type  = authored_entry.wire_type;
            entry.origin.wire_count = authored_entry.wire_count;
            entry.flags             = EntryFlags::Dirty;
            edit.add_entry(entry);
            state.active.push_back(static_cast<EntryId>(last_writer.size()));
            last_writer.push_back(i);
            ++result.entries_added;
        } else {
            const EntryId id = state.active[occurrence];
            edit.set_value(id, value, authored_entry.wire_type,
                           authored_entry.wire_count);
            last_writer[id] = i;
            ++result.entries_updated;
        }
    }
    if (edit.arena().limit_exceeded())
        return typed_edit_error(Status::LimitExceeded);
    MetaStore candidate = commit(base, std::span<const MetaEdit>(&edit, 1U));
    // Recheck inherited ceilings without changing the lower-level edit contract.
    candidate.constrain_resources(0U, 0U);
    if (candidate.resource_limit_exceeded()
        || candidate.entries().size() != last_writer.size()
        || candidate.arena().bytes().size() != output_bytes)
        return typed_edit_error(Status::LimitExceeded);
    const MetadataValidationResult checked = validate_store(candidate,
                                                            validation);
    if (!checked.ok()) {
        MetadataTypedEditingResult failure = typed_edit_validation_error(
            checked, kInvalidMetadataEditingOperationIndex);
        if (failure.failed_entry < last_writer.size())
            failure.failed_operation_index = last_writer[failure.failed_entry];
        return failure;
    }
    result.operations_applied = static_cast<uint32_t>(operations.size());
    *output                   = std::move(candidate);
    return result;
}

const char*
metadata_typed_editing_status_name(MetadataTypedEditingStatus status) noexcept
{
    switch (status) {
    case MetadataTypedEditingStatus::Ok: return "ok";
    case MetadataTypedEditingStatus::NullOutput: return "null_output";
    case MetadataTypedEditingStatus::BaseNotFinalized:
        return "base_not_finalized";
    case MetadataTypedEditingStatus::InvalidOptions: return "invalid_options";
    case MetadataTypedEditingStatus::TooManyOperations:
        return "too_many_operations";
    case MetadataTypedEditingStatus::UnsupportedKeyKind:
        return "unsupported_key_kind";
    case MetadataTypedEditingStatus::InvalidKey: return "invalid_key";
    case MetadataTypedEditingStatus::InvalidValue: return "invalid_value";
    case MetadataTypedEditingStatus::InvalidOperation:
        return "invalid_operation";
    case MetadataTypedEditingStatus::InvalidOccurrence:
        return "invalid_occurrence";
    case MetadataTypedEditingStatus::TargetNotFound: return "target_not_found";
    case MetadataTypedEditingStatus::AmbiguousTarget: return "ambiguous_target";
    case MetadataTypedEditingStatus::TargetAlreadyExists:
        return "target_already_exists";
    case MetadataTypedEditingStatus::LimitExceeded: return "limit_exceeded";
    case MetadataTypedEditingStatus::ValidationFailed:
        return "validation_failed";
    }
    return "unknown";
}

}  // namespace openmeta
