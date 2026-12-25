// SPDX-License-Identifier: Apache-2.0

#include "transfer_report_internal.h"

#include "openmeta/exif_tag_names.h"

#include <algorithm>
#include <charconv>
#include <utility>

namespace openmeta {

const char*
transfer_property_route_name(TransferPropertyRoute route) noexcept
{
    switch (route) {
    case TransferPropertyRoute::Exif: return "exif";
    case TransferPropertyRoute::Xmp: return "xmp";
    case TransferPropertyRoute::Exr: return "exr";
    case TransferPropertyRoute::Iptc: return "iptc";
    }
    return "unknown";
}

const char*
transfer_omission_reason_name(TransferOmissionReason reason) noexcept
{
    switch (reason) {
    case TransferOmissionReason::Unmapped: return "unmapped";
    case TransferOmissionReason::Filtered: return "filtered";
    case TransferOmissionReason::Invalid: return "invalid";
    case TransferOmissionReason::Ambiguous: return "ambiguous";
    case TransferOmissionReason::Conflict: return "conflict";
    case TransferOmissionReason::Unrepresentable: return "unrepresentable";
    }
    return "unknown";
}

namespace {
    using Outcome = detail::ProjectionOutcome;
    using Route   = TransferPropertyRoute;
    using Reason  = TransferOmissionReason;

    bool represented(Outcome outcome) noexcept
    {
        return outcome == Outcome::Emitted || outcome == Outcome::Equivalent;
    }

    Reason omission_reason(Outcome outcome) noexcept
    {
        switch (outcome) {
        case Outcome::Filtered: return Reason::Filtered;
        case Outcome::Invalid: return Reason::Invalid;
        case Outcome::Conflict: return Reason::Conflict;
        case Outcome::Ambiguous: return Reason::Ambiguous;
        case Outcome::Unrepresentable: return Reason::Unrepresentable;
        case Outcome::Unmapped:
        case Outcome::Emitted:
        case Outcome::Equivalent: break;
        }
        return Reason::Unmapped;
    }

    std::string_view text(const MetaStore& store, ByteSpan span) noexcept
    {
        const auto data = store.arena().span(span);
        if (data.empty())
            return {};
        return { reinterpret_cast<const char*>(data.data()), data.size() };
    }

    // Never interpolate values, control bytes or unlimited user keys into logs.
    // Keep the namespace and path budgets separate so a long URI cannot hide
    // the property name. Entry ids disambiguate shortened keys.
    void append_display(std::string* dst, std::string_view value) noexcept
    {
        constexpr size_t limit = 112U;
        for (char c : value.substr(0, limit)) {
            const auto b = static_cast<unsigned char>(c);
            dst->push_back(b >= 0x20U && b <= 0x7eU ? c : '?');
        }
        if (value.size() > limit)
            dst->append("...");
    }

    void append_number(std::string* dst, uint32_t n, int base = 10) noexcept
    {
        char digits[16];
        const auto result = std::to_chars(digits, digits + sizeof(digits), n,
                                          base);
        dst->append(digits, result.ptr);
    }

    std::string display_key(const MetaStore& store, const Entry& entry) noexcept
    {
        const auto& data = entry.key.data;
        std::string out;
        switch (entry.key.kind) {
        case MetaKeyKind::ExifTag: {
            const auto ifd = text(store, data.exif_tag.ifd);
            append_display(&out, ifd);
            out += "/0x";
            append_number(&out, data.exif_tag.tag, 16);
            const auto name = exif_tag_name(ifd, data.exif_tag.tag);
            if (!name.empty()) {
                out += '/';
                append_display(&out, name);
            }
            break;
        }
        case MetaKeyKind::XmpProperty:
            out += '{';
            append_display(&out, text(store, data.xmp_property.schema_ns));
            out += '}';
            append_display(&out, text(store, data.xmp_property.property_path));
            break;
        case MetaKeyKind::ExrAttribute:
            out += "part/";
            append_number(&out, data.exr_attribute.part_index);
            out += '/';
            append_display(&out, text(store, data.exr_attribute.name));
            break;
        case MetaKeyKind::IptcDataset:
            out += "iptc/";
            append_number(&out, data.iptc_dataset.record);
            out += '/';
            append_number(&out, data.iptc_dataset.dataset);
            break;
        default:
            out += "key_kind/";
            append_number(&out, static_cast<uint32_t>(entry.key.kind));
            break;
        }
        return out;
    }
}  // namespace

bool
detail::TransferProjectionTrace::finish(
    const MetaStore& store, const PrepareTransferRequest& request,
    PrepareTransferResult* result) const noexcept
{
    if (request.loss_policy == TransferLossPolicy::Ignore)
        return true;
    auto& report       = result->property_report;
    const auto entries = store.entries();
    const size_t count = copied ? std::min(source_ids.size(), entries.size())
                                : entries.size();
    for (size_t i = 0; i < count; ++i) {
        const Entry& entry = entries[i];
        if (any(entry.flags, EntryFlags::Deleted))
            continue;
        const auto kind            = entry.key.kind;
        const bool exif            = kind == MetaKeyKind::ExifTag;
        const bool iptc            = kind == MetaKeyKind::IptcDataset;
        const bool native_selected = !native.empty()
                                     && ((native_exif && exif)
                                         || (native_iptc && iptc));
        const bool portable_selected
            = !portable.empty()
              && ((exif && !iptc_only && request.xmp_project_exif)
                  || (iptc && request.xmp_project_iptc)
                  || (kind == MetaKeyKind::XmpProperty && !iptc_only
                      && request.xmp_include_existing));
        const bool retained = (native_selected && represented(native[i]))
                              || (portable_selected
                                  && represented(portable[i]));
        bool affected     = false;
        const auto record = [&](Route route, Outcome outcome) noexcept {
            if (represented(outcome))
                return;
            affected = true;
            ++report.omitted;
            if (outcome == Outcome::Filtered)
                ++report.filtered;
            if (retained)
                ++report.retained_elsewhere;
            if (report.details.size() >= request.max_omission_details) {
                report.truncated = true;
                return;
            }
            TransferPropertyOmission item;
            item.source_entry       = copied ? source_ids[i]
                                             : static_cast<EntryId>(i);
            item.route              = route;
            item.reason             = omission_reason(outcome);
            item.retained_elsewhere = retained;
            item.key                = display_key(store, entry);
            report.details.push_back(std::move(item));
        };
        if (!exr.empty())
            record(Route::Exr, exr[i]);
        if (native_selected)
            record(exif ? Route::Exif : Route::Iptc, native[i]);
        if (portable_selected)
            record(Route::Xmp, portable[i]);
        if (affected)
            ++report.affected_entries;
    }
    if (!report.omitted)
        return true;
    // One bounded aggregate warning, even if every source entry was dropped.
    // Existing serializer warnings already cover unsuccessful carrier builds.
    if (result->warnings == 0U)
        ++result->warnings;
    if (!result->message.empty())
        result->message += ". ";
    result->message += "metadata omissions=" + std::to_string(report.omitted);
    for (size_t i = 0; i < std::min<size_t>(report.details.size(), 4U); ++i) {
        const auto& item = report.details[i];
        result->message += " [";
        result->message += transfer_property_route_name(item.route);
        result->message += ' ';
        result->message += item.key;
        result->message += ' ';
        result->message += transfer_omission_reason_name(item.reason);
        result->message += ']';
    }
    if (request.loss_policy == TransferLossPolicy::Strict
        && report.omitted > report.filtered) {
        result->status = TransferStatus::Unsupported;
        result->code   = PrepareTransferCode::PropertyLoss;
        ++result->errors;
        return false;
    }
    return true;
}
}  // namespace openmeta
