// SPDX-License-Identifier: Apache-2.0

#include "openmeta/metadata_editing.h"

#include "openmeta/meta_edit.h"
#include "openmeta/meta_flags.h"
#include "openmeta/meta_key.h"
#include "openmeta/meta_value.h"

#include "metadata_logical_field_internal.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
#include <utility>
#include <vector>

namespace openmeta {
namespace {

    struct LogicalFieldOccurrence final {
        EntryId primary   = kInvalidEntryId;
        EntryId companion = kInvalidEntryId;
    };

    using LogicalFieldEntries
        = std::array<std::vector<LogicalFieldOccurrence>,
                     detail::kMetadataLogicalFieldKindCount>;

    static MetadataEditingResult
    editing_error(MetadataEditingStatus status, uint32_t operation_count,
                  uint32_t failed_operation_index) noexcept
    {
        MetadataEditingResult result;
        result.status                 = status;
        result.failed_operation_index = failed_operation_index;
        result.operation_count        = operation_count;
        return result;
    }

    static bool limits_are_valid(const MetadataEditingLimits& limits) noexcept
    {
        return limits.max_operations != 0U
               && limits.max_operations <= kMetadataEditingMaxOperations
               && limits.max_text_bytes_per_operation != 0U
               && limits.max_text_bytes_per_operation
                      <= kMetadataEditingMaxTextBytesPerOperation
               && limits.max_total_text_bytes != 0U
               && limits.max_total_text_bytes
                      <= kMetadataEditingMaxTotalTextBytes;
    }

    static std::string_view arena_text(const ByteArena& arena,
                                       ByteSpan span) noexcept
    {
        const std::span<const std::byte> bytes = arena.span(span);
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

    static bool repeated_property_path_matches(std::string_view path,
                                               std::string_view base,
                                               uint32_t* parsed_index) noexcept
    {
        if (!parsed_index) {
            return false;
        }
        if (path == base) {
            *parsed_index = 0U;
            return true;
        }
        if (path.size() <= base.size() + 2U
            || path.substr(0U, base.size()) != base || path[base.size()] != '['
            || path.back() != ']') {
            return false;
        }

        uint32_t index = 0U;
        for (size_t i = base.size() + 1U; i + 1U < path.size(); ++i) {
            const char c = path[i];
            if (c < '0' || c > '9') {
                return false;
            }
            const uint32_t digit = static_cast<uint32_t>(c - '0');
            if (index > (std::numeric_limits<uint32_t>::max() - digit) / 10U) {
                return false;
            }
            index = (index * 10U) + digit;
        }
        if (index == 0U) {
            return false;
        }
        *parsed_index = index;
        return true;
    }

    static bool entry_matches_descriptor(
        const MetaStore& store, const Entry& entry,
        const detail::MetadataLogicalFieldDescriptor& descriptor,
        uint32_t* repeated_index, uint8_t* member) noexcept
    {
        if (entry.key.kind != MetaKeyKind::XmpProperty || !member) {
            return false;
        }
        const std::string_view schema
            = arena_text(store.arena(), entry.key.data.xmp_property.schema_ns);
        const bool primary_schema           = schema == descriptor.schema_ns;
        const std::string_view alias_schema = descriptor.alias_schema_ns.empty()
                                                  ? descriptor.schema_ns
                                                  : descriptor.alias_schema_ns;
        const bool alias_schema_match = !descriptor.alias_property_path.empty()
                                        && schema == alias_schema;
        if (!primary_schema && !alias_schema_match) {
            return false;
        }
        const std::string_view path
            = arena_text(store.arena(),
                         entry.key.data.xmp_property.property_path);
        if (!descriptor.repeated) {
            if ((primary_schema && path == descriptor.property_path)
                || (alias_schema_match
                    && path == descriptor.alias_property_path)) {
                *member = 0U;
                return true;
            }
            if (primary_schema && !descriptor.companion_property_path.empty()
                && path == descriptor.companion_property_path) {
                *member = 1U;
                return true;
            }
            return false;
        }
        if (!primary_schema) {
            return false;
        }
        *member = 0U;
        return repeated_property_path_matches(path, descriptor.property_path,
                                              repeated_index);
    }

    static void collect_logical_entries(
        const MetaStore& base, LogicalFieldEntries* active,
        std::array<uint32_t, detail::kMetadataLogicalFieldKindCount>*
            repeated_max) noexcept
    {
        if (!active || !repeated_max) {
            return;
        }
        const std::span<const Entry> entries = base.entries();
        for (EntryId id = 0U; id < entries.size(); ++id) {
            const Entry& entry = entries[id];
            if (entry.key.kind != MetaKeyKind::XmpProperty) {
                continue;
            }
            for (size_t k = 0U; k < active->size(); ++k) {
                const MetadataCreationFieldKind kind
                    = static_cast<MetadataCreationFieldKind>(k);
                detail::MetadataLogicalFieldDescriptor descriptor;
                if (!detail::metadata_logical_field_descriptor(kind,
                                                               &descriptor)) {
                    continue;
                }
                uint32_t repeated_index = 0U;
                uint8_t member         = 0U;
                if (!entry_matches_descriptor(base, entry, descriptor,
                                              &repeated_index, &member)) {
                    continue;
                }
                if (descriptor.repeated
                    && repeated_index > (*repeated_max)[k]) {
                    (*repeated_max)[k] = repeated_index;
                }
                if (!any(entry.flags, EntryFlags::Deleted)) {
                    std::vector<LogicalFieldOccurrence>& occurrences
                        = (*active)[k];
                    // Only singletons have companion properties. They can
                    // form one unambiguous pair in the same source block.
                    // Keep duplicates separately for an explicit RemoveAll.
                    if (!descriptor.companion_property_path.empty()
                        && occurrences.size() == 1U) {
                        LogicalFieldOccurrence& first = occurrences.front();
                        EntryId& slot       = member == 0U ? first.primary
                                                           : first.companion;
                        const EntryId other = member == 0U ? first.companion
                                                           : first.primary;
                        if (slot == kInvalidEntryId && other != kInvalidEntryId
                            && entries[other].origin.block
                                   == entry.origin.block) {
                            slot = id;
                            break;
                        }
                    }
                    auto& occurrence = occurrences.emplace_back();
                    if (member == 0U) {
                        occurrence.primary = id;
                    } else {
                        occurrence.companion = id;
                    }
                }
                break;
            }
        }
    }

    static void select_addition_origin(const MetaStore& base, BlockId* block,
                                       uint32_t* next_order) noexcept
    {
        if (!block || !next_order) {
            return;
        }
        *block      = kInvalidBlockId;
        *next_order = 0U;

        bool have_order                      = false;
        const std::span<const Entry> entries = base.entries();
        for (size_t i = 0U; i < entries.size(); ++i) {
            const Entry& entry = entries[i];
            if (any(entry.flags, EntryFlags::Deleted)
                || entry.key.kind != MetaKeyKind::XmpProperty
                || entry.origin.block >= base.block_count()) {
                continue;
            }
            if (*block == kInvalidBlockId) {
                *block = entry.origin.block;
            }
            if (entry.origin.block != *block) {
                continue;
            }
            if (!have_order || entry.origin.order_in_block >= *next_order) {
                have_order  = true;
                *next_order = entry.origin.order_in_block
                                      == std::numeric_limits<uint32_t>::max()
                                  ? std::numeric_limits<uint32_t>::max()
                                  : entry.origin.order_in_block + 1U;
            }
        }
    }

    static MetadataEditingStatus validate_value_operation(
        const MetadataEditingOperation& operation,
        const detail::MetadataLogicalFieldDescriptor& descriptor,
        const MetadataEditingLimits& limits,
        uint64_t* total_text_bytes) noexcept
    {
        const MetadataCreationField& field = operation.field;
        if (!detail::metadata_logical_value_kind_matches(field, descriptor)) {
            return MetadataEditingStatus::WrongValueKind;
        }
        if (field.value_kind == MetadataCreationValueKind::Text) {
            if (field.text.empty()) {
                return MetadataEditingStatus::EmptyText;
            }
            if (field.text.size() > limits.max_text_bytes_per_operation
                || field.text.size()
                       > kMetadataEditingMaxTextBytesPerOperation) {
                return MetadataEditingStatus::TextTooLong;
            }
            if (!total_text_bytes) {
                return MetadataEditingStatus::InternalError;
            }
            *total_text_bytes += field.text.size();
            if (*total_text_bytes > limits.max_total_text_bytes
                || *total_text_bytes > kMetadataEditingMaxTotalTextBytes) {
                return MetadataEditingStatus::TotalTextTooLong;
            }
            if (!detail::metadata_logical_text_is_valid(field.text)) {
                return MetadataEditingStatus::InvalidText;
            }
        }
        return detail::metadata_logical_field_value_is_valid(field)
                   ? MetadataEditingStatus::Ok
                   : MetadataEditingStatus::InvalidValue;
    }

    static bool append_edit_property(
        MetaEdit* edit,
        const detail::MetadataLogicalFieldDescriptor& descriptor,
        std::string_view path, const MetaValue& value, BlockId block,
        uint32_t order) noexcept
    {
        Entry entry;
        entry.key = make_xmp_property_key(edit->arena(), descriptor.schema_ns,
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
        edit->add_entry(entry);
        return true;
    }

    static bool
    append_edit_field(MetaEdit* edit, const MetadataCreationField& field,
                      const detail::MetadataLogicalFieldDescriptor& descriptor,
                      uint32_t repeated_index, BlockId block,
                      uint32_t order) noexcept
    {
        if (!edit) {
            return false;
        }
        if (!descriptor.companion_property_path.empty()
            && order == std::numeric_limits<uint32_t>::max()) {
            return false;
        }
        std::array<char, 48U> indexed_path {};
        std::string_view path = descriptor.property_path;
        if (descriptor.repeated) {
            path = detail::metadata_logical_indexed_property_path(
                descriptor.property_path, repeated_index, &indexed_path);
            if (path.empty()) {
                return false;
            }
        }
        MetaValue primary;
        MetaValue companion;
        if (!detail::metadata_logical_field_values(edit->arena(), field,
                                                   &primary, &companion)
            || !append_edit_property(edit, descriptor, path, primary, block,
                                     order)) {
            return false;
        }
        if (descriptor.companion_property_path.empty()) {
            return true;
        }
        if (!append_edit_property(edit, descriptor,
                                  descriptor.companion_property_path, companion,
                                  block, order + 1U)) {
            return false;
        }
        return true;
    }

}  // namespace

MetadataEditingOperation
make_metadata_edit_add(const MetadataCreationField& field) noexcept
{
    MetadataEditingOperation operation;
    operation.kind  = MetadataEditingOperationKind::Add;
    operation.field = field;
    return operation;
}


MetadataEditingOperation
make_metadata_edit_set(const MetadataCreationField& field,
                       uint32_t occurrence) noexcept
{
    MetadataEditingOperation operation;
    operation.kind       = MetadataEditingOperationKind::Set;
    operation.field      = field;
    operation.occurrence = occurrence;
    return operation;
}


MetadataEditingOperation
make_metadata_edit_remove(MetadataCreationFieldKind kind,
                          uint32_t occurrence) noexcept
{
    MetadataEditingOperation operation;
    operation.kind       = MetadataEditingOperationKind::Remove;
    operation.field.kind = kind;
    operation.occurrence = occurrence;
    return operation;
}


MetadataEditingOperation
make_metadata_edit_remove_all(MetadataCreationFieldKind kind) noexcept
{
    return make_metadata_edit_remove(kind, kMetadataEditingAllOccurrences);
}


MetadataEditingResult
edit_metadata(const MetaStore& base, const MetadataEditingRequest& request,
              MetaStore* out_store)
{
    const uint32_t operation_count
        = request.operations.size() > std::numeric_limits<uint32_t>::max()
              ? std::numeric_limits<uint32_t>::max()
              : static_cast<uint32_t>(request.operations.size());
    if (!out_store) {
        return editing_error(MetadataEditingStatus::NullOutput, operation_count,
                             kInvalidMetadataEditingOperationIndex);
    }
    if (!base.is_finalized()) {
        return editing_error(MetadataEditingStatus::BaseNotFinalized,
                             operation_count,
                             kInvalidMetadataEditingOperationIndex);
    }
    if (base.resource_limit_exceeded()) {
        return editing_error(MetadataEditingStatus::ResourceLimitExceeded,
                             operation_count,
                             kInvalidMetadataEditingOperationIndex);
    }
    if (!limits_are_valid(request.limits)) {
        return editing_error(MetadataEditingStatus::InvalidLimits,
                             operation_count,
                             kInvalidMetadataEditingOperationIndex);
    }
    if (request.operations.size() > request.limits.max_operations
        || request.operations.size() > kMetadataEditingMaxOperations) {
        return editing_error(MetadataEditingStatus::TooManyOperations,
                             operation_count,
                             kInvalidMetadataEditingOperationIndex);
    }
    if (request.operations.empty()) {
        *out_store = base;
        MetadataEditingResult result;
        return result;
    }

    LogicalFieldEntries active;
    std::array<uint32_t, detail::kMetadataLogicalFieldKindCount> repeated_max {};
    collect_logical_entries(base, &active, &repeated_max);

    BlockId addition_block  = kInvalidBlockId;
    uint32_t addition_order = 0U;
    select_addition_origin(base, &addition_block, &addition_order);

    MetaEdit edit;
    edit.reserve_ops(request.operations.size() * 2U);
    uint64_t total_text_bytes = 0U;
    uint32_t added            = 0U;
    uint32_t updated          = 0U;
    uint32_t removed          = 0U;

    for (uint32_t i = 0U; i < operation_count; ++i) {
        const MetadataEditingOperation& operation = request.operations[i];
        detail::MetadataLogicalFieldDescriptor descriptor;
        if (!detail::metadata_logical_field_descriptor(operation.field.kind,
                                                       &descriptor)) {
            return editing_error(MetadataEditingStatus::WrongValueKind,
                                 operation_count, i);
        }
        const size_t kind_index = static_cast<size_t>(operation.field.kind);
        if (kind_index >= active.size()) {
            return editing_error(MetadataEditingStatus::WrongValueKind,
                                 operation_count, i);
        }
        std::vector<LogicalFieldOccurrence>& matches = active[kind_index];

        if (operation.kind == MetadataEditingOperationKind::Add) {
            if (operation.occurrence != 0U) {
                return editing_error(MetadataEditingStatus::InvalidOccurrence,
                                     operation_count, i);
            }
            const MetadataEditingStatus value_status
                = validate_value_operation(operation, descriptor,
                                           request.limits, &total_text_bytes);
            if (value_status != MetadataEditingStatus::Ok) {
                return editing_error(value_status, operation_count, i);
            }
            if (!descriptor.repeated && !matches.empty()) {
                return editing_error(
                    MetadataEditingStatus::SingletonAlreadyExists,
                    operation_count, i);
            }
            const uint32_t group_entry_count
                = descriptor.companion_property_path.empty() ? 1U : 2U;
            const uint64_t predicted_id
                = static_cast<uint64_t>(base.entries().size()) + added;
            if (predicted_id + group_entry_count > kInvalidEntryId) {
                return editing_error(MetadataEditingStatus::EntryLimitExceeded,
                                     operation_count, i);
            }
            if (group_entry_count == 2U
                && addition_order == std::numeric_limits<uint32_t>::max()) {
                return editing_error(MetadataEditingStatus::EntryLimitExceeded,
                                     operation_count, i);
            }
            uint32_t repeated_index = 0U;
            if (descriptor.repeated) {
                if (repeated_max[kind_index]
                    == std::numeric_limits<uint32_t>::max()) {
                    return editing_error(
                        MetadataEditingStatus::EntryLimitExceeded,
                        operation_count, i);
                }
                repeated_index = ++repeated_max[kind_index];
                if (repeated_index == 0U) {
                    repeated_index = ++repeated_max[kind_index];
                }
            }
            LogicalFieldOccurrence occurrence;
            if (!append_edit_field(&edit, operation.field, descriptor,
                                   repeated_index, addition_block,
                                   addition_order)) {
                return editing_error(MetadataEditingStatus::InternalError,
                                     operation_count, i);
            }
            occurrence.primary = static_cast<EntryId>(predicted_id);
            if (group_entry_count == 2U) {
                occurrence.companion = static_cast<EntryId>(predicted_id + 1U);
            }
            matches.push_back(occurrence);
            if (addition_order
                <= std::numeric_limits<uint32_t>::max() - group_entry_count) {
                addition_order += group_entry_count;
            } else {
                addition_order = std::numeric_limits<uint32_t>::max();
            }
            added += group_entry_count;
            continue;
        }

        if (operation.kind == MetadataEditingOperationKind::Set) {
            if (operation.occurrence == kMetadataEditingAllOccurrences
                || (!descriptor.repeated && operation.occurrence != 0U)) {
                return editing_error(MetadataEditingStatus::InvalidOccurrence,
                                     operation_count, i);
            }
            const MetadataEditingStatus value_status
                = validate_value_operation(operation, descriptor,
                                           request.limits, &total_text_bytes);
            if (value_status != MetadataEditingStatus::Ok) {
                return editing_error(value_status, operation_count, i);
            }
            if (!descriptor.repeated && matches.size() > 1U) {
                return editing_error(MetadataEditingStatus::AmbiguousTarget,
                                     operation_count, i);
            }
            if (operation.occurrence >= matches.size()) {
                return editing_error(MetadataEditingStatus::TargetNotFound,
                                     operation_count, i);
            }
            LogicalFieldOccurrence& occurrence = matches[operation.occurrence];
            if (occurrence.primary == kInvalidEntryId
                || (!descriptor.companion_property_path.empty()
                    && occurrence.companion == kInvalidEntryId)) {
                return editing_error(MetadataEditingStatus::AmbiguousTarget,
                                     operation_count, i);
            }
            MetaValue primary;
            MetaValue companion;
            if (!detail::metadata_logical_field_values(edit.arena(),
                                                       operation.field,
                                                       &primary, &companion)) {
                return editing_error(MetadataEditingStatus::InternalError,
                                     operation_count, i);
            }
            edit.set_value(occurrence.primary, primary);
            ++updated;
            if (!descriptor.companion_property_path.empty()) {
                edit.set_value(occurrence.companion, companion);
                ++updated;
            }
            continue;
        }

        if (operation.kind == MetadataEditingOperationKind::Remove) {
            if (!descriptor.repeated && operation.occurrence != 0U
                && operation.occurrence != kMetadataEditingAllOccurrences) {
                return editing_error(MetadataEditingStatus::InvalidOccurrence,
                                     operation_count, i);
            }
            if (matches.empty()) {
                return editing_error(MetadataEditingStatus::TargetNotFound,
                                     operation_count, i);
            }
            if (operation.occurrence == kMetadataEditingAllOccurrences) {
                for (size_t m = 0U; m < matches.size(); ++m) {
                    if (matches[m].primary != kInvalidEntryId) {
                        edit.tombstone(matches[m].primary);
                        ++removed;
                    }
                    if (matches[m].companion != kInvalidEntryId) {
                        edit.tombstone(matches[m].companion);
                        ++removed;
                    }
                }
                matches.clear();
                continue;
            }
            if (!descriptor.repeated && matches.size() > 1U) {
                return editing_error(MetadataEditingStatus::AmbiguousTarget,
                                     operation_count, i);
            }
            if (operation.occurrence >= matches.size()) {
                return editing_error(MetadataEditingStatus::TargetNotFound,
                                     operation_count, i);
            }
            LogicalFieldOccurrence& occurrence = matches[operation.occurrence];
            if (occurrence.primary == kInvalidEntryId
                || (!descriptor.companion_property_path.empty()
                    && occurrence.companion == kInvalidEntryId)) {
                return editing_error(MetadataEditingStatus::AmbiguousTarget,
                                     operation_count, i);
            }
            edit.tombstone(occurrence.primary);
            ++removed;
            if (occurrence.companion != kInvalidEntryId) {
                edit.tombstone(occurrence.companion);
                ++removed;
            }
            matches.erase(matches.begin() + operation.occurrence);
            continue;
        }

        return editing_error(MetadataEditingStatus::InvalidOperationKind,
                             operation_count, i);
    }

    MetaStore edited = commit(base, std::span<const MetaEdit>(&edit, 1U));
    if (edited.resource_limit_exceeded()) {
        return editing_error(MetadataEditingStatus::ResourceLimitExceeded,
                             operation_count,
                             kInvalidMetadataEditingOperationIndex);
    }
    *out_store       = std::move(edited);

    MetadataEditingResult result;
    result.operation_count    = operation_count;
    result.operations_applied = operation_count;
    result.entries_added      = added;
    result.entries_updated    = updated;
    result.entries_removed    = removed;
    return result;
}


const char*
metadata_editing_operation_kind_name(MetadataEditingOperationKind kind) noexcept
{
    switch (kind) {
    case MetadataEditingOperationKind::Add: return "add";
    case MetadataEditingOperationKind::Set: return "set";
    case MetadataEditingOperationKind::Remove: return "remove";
    }
    return "unknown";
}


const char*
metadata_editing_status_name(MetadataEditingStatus status) noexcept
{
    switch (status) {
    case MetadataEditingStatus::Ok: return "ok";
    case MetadataEditingStatus::NullOutput: return "null_output";
    case MetadataEditingStatus::BaseNotFinalized: return "base_not_finalized";
    case MetadataEditingStatus::InvalidLimits: return "invalid_limits";
    case MetadataEditingStatus::TooManyOperations: return "too_many_operations";
    case MetadataEditingStatus::InvalidOperationKind:
        return "invalid_operation_kind";
    case MetadataEditingStatus::InvalidOccurrence: return "invalid_occurrence";
    case MetadataEditingStatus::WrongValueKind: return "wrong_value_kind";
    case MetadataEditingStatus::EmptyText: return "empty_text";
    case MetadataEditingStatus::TextTooLong: return "text_too_long";
    case MetadataEditingStatus::TotalTextTooLong: return "total_text_too_long";
    case MetadataEditingStatus::InvalidText: return "invalid_text";
    case MetadataEditingStatus::InvalidValue: return "invalid_value";
    case MetadataEditingStatus::SingletonAlreadyExists:
        return "singleton_already_exists";
    case MetadataEditingStatus::TargetNotFound: return "target_not_found";
    case MetadataEditingStatus::AmbiguousTarget: return "ambiguous_target";
    case MetadataEditingStatus::EntryLimitExceeded:
        return "entry_limit_exceeded";
    case MetadataEditingStatus::InternalError: return "internal_error";
    case MetadataEditingStatus::ResourceLimitExceeded:
        return "resource_limit_exceeded";
    }
    return "unknown";
}

}  // namespace openmeta
