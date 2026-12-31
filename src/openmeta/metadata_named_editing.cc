// SPDX-License-Identifier: Apache-2.0

#include "openmeta/metadata_named_editing.h"

#include "metadata_named_editing_internal.h"
#include "xmp_structure_internal.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace openmeta {
namespace {

    using Kind                 = MetaKeyKind;
    using Mode                 = MetadataNamedEditMode;
    using Status               = MetadataNamedEditStatus;
    using Reason               = MetadataNamedStatus;
    using Result               = MetadataNamedEditResult;
    using Target               = detail::NamedEditTarget;
    using Plan                 = detail::NamedEditPlan;
    using View                 = std::string_view;
    constexpr uint32_t kAbsent = kInvalidMetadataCreationFieldIndex;

    Result error(Status status, uint32_t index = kAbsent,
                 Reason reason = Reason::Ok) noexcept
    {
        Result result;
        result.status       = status;
        result.failed_field = index;
        if (reason != Reason::Ok)
            result.named = { reason, index };
        return result;
    }

    Result invalid(const MetadataNamedResult& named) noexcept
    {
        auto result  = error(Status::InvalidRequest, named.failed_field);
        result.named = named;
        return result;
    }

    // A timestamp owns its optional fractional seconds and offset. An explicit
    // edit of just an offset does not confer permission to remove the date.
    bool matches_exif(const Target& target, const MetaKeyView& key) noexcept
    {
        const auto& value = key.data.exif_tag;
        if (target.group == value.ifd && target.id == value.tag)
            return true;
        if ((target.group == "exififd"
             && ((target.id >= 0x9010U && target.id <= 0x9012U)
                 || (target.id >= 0x9290U && target.id <= 0x9292U)))
            || (target.group == "gpsifd"
                && (target.id == 7U || target.id == 29U)))
            return false;
        const uint32_t group = detail::named_exif_group(target.group,
                                                        target.id);
        return group != 0U
               && group == detail::named_exif_group(value.ifd, value.tag);
    }

    bool matches(const Target& target, const MetaKeyView& key) noexcept
    {
        if (target.kind != key.kind)
            return false;
        if (key.kind == Kind::ExifTag)
            return matches_exif(target, key);
        if (key.kind == Kind::IptcDataset)
            return key.data.iptc_dataset.record == 2U
                   && key.data.iptc_dataset.dataset == target.id;
        const auto& xmp = key.data.xmp_property;
        if (xmp.schema_ns != target.group
            || !xmp.property_path.starts_with(target.path))
            return false;
        const View rest = xmp.property_path.substr(target.path.size());
        if (target.record)
            return rest.empty() || rest.starts_with('[')
                   || rest.starts_with('/');
        if (target.list)
            return rest.empty() || rest.starts_with('[');
        if (target.language.empty())
            return rest.empty();
        constexpr View marker = "[@xml:lang=";
        return rest.starts_with(marker) && rest.ends_with(']')
               && detail::xmp_structure_language_equal(
                   rest.substr(marker.size(), rest.size() - marker.size() - 1U),
                   target.language);
    }

    // A list of simple values cannot own nested records or qualifiers.
    // An empty root marks the array itself. The other members are [N].
    bool list_ordinal(View suffix, uint32_t* ordinal)
    {
        if (!suffix.starts_with('[') || !suffix.ends_with(']')
            || suffix.size() < 3U || suffix[1] == '0')
            return false;
        const auto* last  = suffix.data() + suffix.size() - 1U;
        const auto parsed = std::from_chars(suffix.data() + 1U, last, *ordinal);
        return parsed.ec == std::errc {} && parsed.ptr == last
               && *ordinal != 0U;
    }

    // The index in the property path is authoritative. Hosts can supply a
    // finalized store whose insertion order differs from the XMP sequence.
    bool ordered_text(const MetaStore& base, const Target& target,
                      std::span<const EntryId> ids, std::vector<View>* values)
    {
        for (const auto id : ids) {
            const Entry& entry = base.entry(id);
            size_t position    = values->size();
            if (target.kind == Kind::XmpProperty) {
                const auto key    = detail::named_key_view(entry.key,
                                                           base.arena());
                const auto suffix = key.data.xmp_property.property_path.substr(
                    target.path.size());
                if (suffix.empty() && entry.value.kind == MetaValueKind::Empty)
                    continue;
                uint32_t ordinal = 0U;
                if (!list_ordinal(suffix, &ordinal) || ordinal > ids.size())
                    return false;
                position = ordinal - 1U;
            }
            const auto& value = entry.value;
            if (value.kind != MetaValueKind::Text
                && value.kind != MetaValueKind::Bytes
                && !(value.kind == MetaValueKind::Array
                     && value.elem_type == MetaElementType::U8))
                return false;
            auto payload = base.arena().span(value.data.span);
            if (payload.size() != value.data.span.size)
                return false;
            if (target.kind == Kind::ExifTag && !payload.empty()
                && payload.back() == std::byte { 0 })
                payload = payload.first(payload.size() - 1U);
            if (payload.empty()
                || payload.size() > kMetadataCreationMaxTextBytesPerField)
                return false;
            if (values->size() <= position)
                values->resize(position + 1U);
            if (!(*values)[position].empty())
                return false;
            (*values)[position]
                = View(reinterpret_cast<const char*>(payload.data()),
                       payload.size());
        }
        return std::none_of(values->begin(), values->end(),
                            [](View s) { return s.empty(); });
    }

    // Reuse the native creation and reconciliation rules for the full list.
    // Only missing suffixes are committed. A missing peer receives the same
    // prefix. Two different existing lists never vote one another away.
    Result select_fields(const MetaStore& base, Plan* plan, Mode mode,
                         std::span<const MetadataAssignment> fields,
                         std::vector<MetadataAssignment>* expanded,
                         std::vector<uint8_t>* retired)
    {
        const bool append = mode == Mode::Append;
        std::vector<EntryId> ids;
        for (const auto& field : plan->fields) {
            bool present = false;
            std::vector<View> prefix;
            for (const auto& target : field.targets) {
                ids.clear();
                for (EntryId id = 0U; id < base.entries().size(); ++id) {
                    const Entry& entry = base.entry(id);
                    if (entry.key.kind != target.kind
                        || any(entry.flags, EntryFlags::Deleted))
                        continue;
                    const auto key = detail::named_key_view(entry.key,
                                                            base.arena());
                    if (!matches(target, key))
                        continue;
                    if (mode == Mode::Add)
                        return error(Status::AlreadyExists, field.index);
                    present = true;
                    if (append) {
                        if (ids.size() >= kMetadataCreationMaxFields + 1U)
                            return error(Status::InvalidRequest, field.index,
                                         Reason::LimitExceeded);
                        ids.push_back(id);
                    } else {
                        if (target.list && target.kind == Kind::XmpProperty) {
                            const auto suffix
                                = key.data.xmp_property.property_path.substr(
                                    target.path.size());
                            uint32_t ordinal = 0U;
                            if (suffix.empty()
                                    ? entry.value.kind != MetaValueKind::Empty
                                    : !list_ordinal(suffix, &ordinal))
                                return error(Status::IncompatibleMetadata,
                                             field.index);
                        }
                        // An indexed record assignment cannot silently drop a
                        // sibling or an unknown extension of the old record.
                        if (mode == Mode::Replace && target.record
                            && plan->requested.find_all(key).empty())
                            return error(Status::IncompatibleMetadata,
                                         field.index);
                        (*retired)[id] = 1U;
                    }
                }
                if (append && !ids.empty()) {
                    std::vector<View> old;
                    if (!ordered_text(base, target, ids, &old)
                        || (!prefix.empty() && !old.empty() && old != prefix))
                        return error(Status::IncompatibleMetadata, field.index);
                    if (prefix.empty())
                        prefix = std::move(old);
                }
            }
            if (!present && (mode == Mode::Replace || mode == Mode::Remove))
                return error(Status::Missing, field.index);
            if (fields.size() + expanded->size() + prefix.size()
                > kMetadataCreationMaxFields)
                return error(Status::InvalidRequest, field.index,
                             Reason::LimitExceeded);
            for (const auto text : prefix)
                expanded->push_back({ fields[field.index].name, text });
        }
        return {};
    }

    bool charset(const MetaKeyView& key) noexcept
    {
        return key.kind == Kind::IptcDataset
               && key.data.iptc_dataset.record == 1U
               && key.data.iptc_dataset.dataset == 90U;
    }

    bool gps_version(const MetaKeyView& key) noexcept
    {
        return key.kind == Kind::ExifTag && key.data.exif_tag.ifd == "gpsifd"
               && key.data.exif_tag.tag == 0U;
    }

    bool companion_survives(const MetaStore& input, const Plan& plan,
                            std::span<const uint8_t> retired) noexcept
    {
        const auto removed = [&](View group, uint16_t tag) {
            const auto key   = make_exif_tag_key_view(group, tag);
            const auto found = input.find_all(key);
            return !found.empty() && retired[found.front()]
                   && plan.requested.find_all(key).empty();
        };
        const bool artist   = removed("ifd0", 0x013bU);
        const bool software = removed("ifd0", 0x0131U);
        const bool version  = removed("exififd", 0x9000U);
        if (!artist && !software && !version)
            return true;
        for (EntryId id = 0U; id < input.entries().size(); ++id) {
            const Entry& entry = input.entry(id);
            if (retired[id] || entry.key.kind != Kind::ExifTag
                || any(entry.flags, EntryFlags::Deleted))
                continue;
            const auto key
                = detail::named_key_view(entry.key, input.arena()).data.exif_tag;
            if (key.ifd == "exififd") {
                if ((artist && (key.tag == 0xa437U || key.tag == 0xa438U))
                    || (software && key.tag >= 0xa439U && key.tag <= 0xa43cU))
                    return false;
                // Keep the interpretation of an inherited ExifIFD. Changing
                // character sets or versioned values needs an explicit migration.
                if (version)
                    return false;
            }
            if (version && key.ifd == "ifd0"
                && entry.value.kind == MetaValueKind::Text
                && detail::named_value_has_non_ascii(entry, input.arena()))
                return false;
        }
        return true;
    }

    void add_operation(Plan* plan, const MetadataTypedEditingOperation& op)
    {
        const auto kind = op.entry.key.kind;
        plan->has_exif |= kind == Kind::ExifTag;
        plan->has_xmp |= kind == Kind::XmpProperty;
        plan->has_iptc |= kind == Kind::IptcDataset;
        plan->operations.push_back(op);
    }

    Result build_operations(const MetaStore& input, Mode mode,
                            std::span<const uint8_t> retired, Plan* plan)
    {
        if (!companion_survives(input, *plan, retired))
            return error(Status::IncompatibleMetadata);
        EntryId marker    = kInvalidEntryId;
        bool other_iptc   = false;
        bool removed_iptc = false;
        bool removed_gps  = false;
        bool other_gps    = false;
        uint32_t removed  = 0U;
        const auto retire = [&](const MetaKeyView& key) {
            MetadataTypedEditingOperation op;
            op.kind       = MetadataEditingOperationKind::Remove;
            op.entry.key  = key;
            op.occurrence = kMetadataEditingAllOccurrences;
            add_operation(plan, op);
        };
        for (EntryId id = 0U; id < input.entries().size(); ++id) {
            const auto& entry = input.entry(id);
            if (any(entry.flags, EntryFlags::Deleted))
                continue;
            if (entry.key.kind == Kind::ExifTag && mode == Mode::Remove) {
                const auto key = detail::named_key_view(entry.key,
                                                        input.arena())
                                     .data.exif_tag;
                if (key.ifd == "gpsifd" && key.tag != 0U) {
                    removed_gps |= retired[id] != 0U;
                    other_gps |= retired[id] == 0U;
                }
            }
            if (entry.key.kind == Kind::IptcDataset) {
                if (charset(detail::named_key_view(entry.key, input.arena())))
                    marker = id;
                else if (retired[id])
                    removed_iptc = true;
                else
                    other_iptc = true;
            }
            if (!retired[id])
                continue;
            const auto key = detail::named_key_view(entry.key, input.arena());
            if (++removed > kMetadataTypedEditingMaxOperations)
                return error(Status::InvalidRequest, kAbsent,
                             Reason::LimitExceeded);
            const auto existing = input.find_all(key);
            if (existing.empty())
                return error(Status::IncompatibleMetadata);
            if (existing.front() == id)
                retire(key);
        }
        if (mode == Mode::Remove && removed_iptc && !other_iptc
            && marker != kInvalidEntryId)
            retire(make_iptc_dataset_key_view(1U, 90U));
        if (removed_gps && !other_gps) {
            const auto version = make_exif_tag_key_view("gpsifd", 0U);
            if (!input.find_all(version).empty())
                retire(version);
        }

        const auto& request = plan->requested;
        for (EntryId id = 0U; id < request.entries().size(); ++id) {
            const Entry& candidate = request.entry(id);
            if (candidate.key.kind == Kind::Comment
                || candidate.key.kind == Kind::PngText)
                continue;
            MetadataTypedEditingOperation op;
            if (!detail::named_authoring_view(candidate, request.arena(),
                                              &op.entry))
                return error(Status::IncompatibleMetadata);
            const auto key      = op.entry.key;
            const auto existing = input.find_all(key);
            if (charset(key) && (other_iptc || marker != kInvalidEntryId)
                && !detail::named_iptc_utf8(input))
                return error(Status::IncompatibleMetadata);
            if (!existing.empty() && !retired[existing.front()]) {
                // Preserve a compatible structural marker or a verified
                // prefix of an appended list. Never insert a second root.
                const auto wanted = request.find_all(key);
                const auto found  = std::find(wanted.begin(), wanted.end(), id);
                if (found == wanted.end() || wanted.size() < existing.size())
                    return error(Status::IncompatibleMetadata);
                const auto pos = static_cast<size_t>(found - wanted.begin());
                if (mode != Mode::Append && !charset(key) && !gps_version(key)
                    && candidate.value.kind != MetaValueKind::Empty)
                    return error(Status::IncompatibleMetadata);
                if (pos < existing.size()) {
                    if (!detail::named_value_equal(request, candidate, input,
                                                   input.entry(existing[pos])))
                        return error(Status::IncompatibleMetadata);
                    continue;
                }
            }
            if (plan->operations.size() >= kMetadataTypedEditingMaxOperations)
                return error(Status::InvalidRequest, kAbsent,
                             Reason::LimitExceeded);
            add_operation(plan, op);
        }
        return {};
    }

}  // namespace

MetadataNamedEditResult
detail::prepare_named_edits(MetadataNamedEditMode mode,
                            std::span<const MetadataAssignment> fields,
                            const MetadataNamedOptions& options,
                            bool native_iptc, NamedEditPlan* plan) noexcept
{
    if (mode > Mode::Append || fields.empty())
        return error(Status::InvalidRequest, kAbsent, Reason::InvalidOptions);
    if (mode == Mode::Remove) {
        plan->requested.finalize();
    } else {
        const auto made = build_named_store(fields, &plan->requested, options,
                                            &plan->bounds, native_iptc,
                                            &plan->exif);
        if (!made.ok())
            return invalid(made);
    }
    const auto described = describe_named_edits(mode, fields, options,
                                                native_iptc, plan);
    return described.ok() ? MetadataNamedEditResult {} : invalid(described);
}

MetadataNamedEditResult
detail::plan_named_edits(const MetaStore& input, MetadataNamedEditMode mode,
                         std::span<const MetadataAssignment> fields,
                         const MetadataNamedOptions& options, bool native_iptc,
                         NamedEditPlan* plan) noexcept
{
    if (!input.is_finalized() || input.resource_limit_exceeded())
        return error(Status::InputReadFailed);
    const MetadataTypedEditingOptions limits;
    if (input.entries().size() > limits.max_entries
        || input.arena().bytes().size() > limits.max_arena_bytes)
        return error(Status::InvalidRequest, kAbsent, Reason::LimitExceeded);
    const auto context = finish_named_exif_request(plan->exif, input, fields,
                                                   &plan->requested);
    if (!context.ok())
        return error(Status::IncompatibleMetadata, context.failed_field,
                     context.status);

    std::vector<uint8_t> retired(input.entries().size(), 0U);
    std::vector<MetadataAssignment> expanded;
    const auto selection = select_fields(input, plan, mode, fields, &expanded,
                                         &retired);
    if (!selection.ok())
        return selection;
    if (!expanded.empty()) {
        // Caller budgets apply to the submitted assignments. The expanded
        // list must still fit all hard creation and typed operation limits.
        auto expanded_options           = options;
        expanded_options.max_fields     = kMetadataCreationMaxFields;
        expanded_options.max_text_bytes = kMetadataCreationMaxTotalTextBytes;
        const size_t before             = expanded.size();
        expanded.insert(expanded.end(), fields.begin(), fields.end());
        const auto made = build_named_store(expanded, &plan->requested,
                                            expanded_options, &plan->bounds,
                                            native_iptc, &plan->exif);
        if (!made.ok()) {
            const uint32_t index
                = made.failed_field >= before
                          && made.failed_field < expanded.size()
                      ? static_cast<uint32_t>(made.failed_field - before)
                      : kAbsent;
            return error(Status::IncompatibleMetadata, index, made.status);
        }
    }
    return build_operations(input, mode, retired, plan);
}

MetadataNamedEditResult
edit_named_metadata(const MetaStore& input, MetadataNamedEditMode mode,
                    std::span<const MetadataAssignment> fields,
                    MetaStore* output,
                    const MetadataNamedOptions& options) noexcept
{
    if (!output)
        return error(Status::NullOutput);
    detail::NamedEditPlan plan;
    auto result = detail::prepare_named_edits(mode, fields, options, true,
                                              &plan);
    if (!result.ok())
        return result;
    if (plan.comment != kAbsent || !plan.png.empty())
        return error(Status::InvalidRequest,
                     std::min(plan.comment, plan.png.empty()
                                                ? kAbsent
                                                : plan.png.front().field),
                     Reason::Unsupported);
    result = detail::plan_named_edits(input, mode, fields, options, true,
                                      &plan);
    if (!result.ok())
        return result;
    MetadataTypedEditingOptions edit;
    edit.add_policy    = MetadataTypedEditingAddPolicy::Append;
    const auto applied = edit_metadata_typed(input, plan.operations, output,
                                             edit);
    if (!applied.ok()) {
        result.status                 = Status::EditFailed;
        result.named.validation_issue = applied.validation_issue;
        return result;
    }
    result.added   = applied.entries_added;
    result.removed = applied.entries_removed;
    return result;
}

const char*
metadata_named_edit_status_name(MetadataNamedEditStatus status) noexcept
{
    switch (status) {
    case Status::Ok: return "ok";
    case Status::NullOutput: return "null_output";
    case Status::UnsupportedFormat: return "unsupported_format";
    case Status::InvalidRequest: return "invalid_request";
    case Status::InputReadFailed: return "input_read_failed";
    case Status::UnsafeCarrier: return "unsafe_carrier";
    case Status::IncompatibleMetadata: return "incompatible_metadata";
    case Status::AlreadyExists: return "already_exists";
    case Status::Missing: return "missing";
    case Status::PreparationFailed: return "preparation_failed";
    case Status::EditFailed: return "edit_failed";
    case Status::VerificationFailed: return "verification_failed";
    }
    return "unknown";
}

}  // namespace openmeta
