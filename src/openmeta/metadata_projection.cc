// SPDX-License-Identifier: Apache-2.0

#include "metadata_learning_fields_internal.h"
#include "metadata_raster_tags_internal.h"
#include "metadata_structured_fields_internal.h"
#include "metadata_text_fields_internal.h"
#include "transfer_report_internal.h"
#include "transfer_xmp_internal.h"

#include "openmeta/exif_tag_names.h"

#include <algorithm>
#include <charconv>
#include <cstring>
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
    case TransferOmissionReason::TargetImage: return "target_image";
    case TransferOmissionReason::TargetOverride: return "target_override";
    case TransferOmissionReason::Reindexed: return "reindexed";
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

    std::string_view
    structured_failure_name(detail::StructuredCaptureFailure failure) noexcept
    {
        using Failure = detail::StructuredCaptureFailure;
        switch (failure) {
        case Failure::ValueType: return "value-type";
        case Failure::WrongWireType: return "wire-type";
        case Failure::ShortHeader: return "short-header";
        case Failure::ZeroDimensions: return "zero-dimensions";
        case Failure::MissingOrWrongBom: return "bom-missing-or-invalid";
        case Failure::InvalidUtf16: return "utf16-invalid";
        case Failure::TooManySettings: return "too-many-settings";
        case Failure::MissingSettings: return "missing-settings";
        case Failure::InvalidName: return "invalid-name";
        case Failure::TableSize: return "table-size";
        case Failure::ZeroDenominator: return "zero-denominator";
        case Failure::CfaLength: return "cfa-length";
        case Failure::CfaValue: return "cfa-value";
        case Failure::NotStructuredTag:
        case Failure::None: break;
        }
        return {};
    }

    std::string_view
    user_comment_failure_name(detail::UserCommentFailure failure) noexcept
    {
        using Failure = detail::UserCommentFailure;
        switch (failure) {
        case Failure::ShortHeader: return "short-header";
        case Failure::UnsupportedEncoding: return "unsupported-encoding";
        case Failure::OddUtf16Size: return "utf16-size";
        case Failure::InvalidText: return "malformed-text";
        case Failure::None: break;
        }
        return {};
    }

    std::string_view learning_opt_out_in_failure_name(
        detail::LearningOptOutInFailure failure) noexcept
    {
        using Failure = detail::LearningOptOutInFailure;
        switch (failure) {
        case Failure::InvalidLimit: break;
        case Failure::ShortData: return "short-data";
        case Failure::OddSize: return "odd-size";
        case Failure::SetCount: return "set-count";
        case Failure::PayloadSize: return "payload-size";
        case Failure::DefaultUsage: return "default-usage";
        case Failure::InvalidSetting: return "invalid-setting";
        case Failure::DuplicateUsage: return "duplicate-usage";
        case Failure::ValueType: return "value-type";
        case Failure::LengthMismatch: return "length-mismatch";
        case Failure::None: break;
        }
        return {};
    }

    std::string_view exif_version_diagnostic(const MetaStore& source,
                                             uint32_t* version) noexcept
    {
        *version       = 0U;
        const auto ids = source.find_all(
            make_exif_tag_key_view("exififd", 0x9000U));
        if (ids.empty())
            return {};
        if (ids.size() > 1U)
            return "version-invalid-or-duplicate";
        const Entry& entry = source.entry(ids.front());
        if (any(entry.flags, EntryFlags::Unreadable | EntryFlags::Truncated))
            return "version-incomplete";
        if (!detail::exif_version_value(source.arena(), entry.value, 0x9000U,
                                        version))
            return "version-invalid-or-duplicate";
        return {};
    }

    std::string_view text(const MetaStore& store, ByteSpan span) noexcept
    {
        const auto data = store.arena().span(span);
        if (data.empty())
            return {};
        return { reinterpret_cast<const char*>(data.data()), data.size() };
    }

    // Directory links and the MPF index are container bookkeeping. The JPEG
    // editor updates the destination index independently of EXIF and XMP.
    // Keep private pointers and MPF view attributes subject to loss checks.
    bool structural_entry(const MetaStore& store, const Entry& entry) noexcept
    {
        const auto& key = entry.key.data.exif_tag;
        const auto ifd  = text(store, key.ifd);
        return detail::is_regenerated_ifd_pointer(ifd, key.tag)
               || (key.tag >= 0xB000U && key.tag <= 0xB004U && ifd == "mpf0");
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

    std::string_view comment_failure(const MetaStore& source,
                                     const Entry& entry, Route route) noexcept
    {
        const auto& value = entry.value;
        if (value.kind != MetaValueKind::Bytes)
            return "value-type";
        const auto raw = source.arena().span(value.data.span);
        if (value.count != value.data.span.size || raw.size() != value.count)
            return "length-mismatch";

        // The EXIF route can copy opaque bytes, except when converting
        // big-endian Unicode. The XMP route always needs logical text.
        const bool little = !any(entry.flags, EntryFlags::ValueBigEndian);
        if (route == Route::Exif
            && (little || raw.size() < 8U
                || std::memcmp(raw.data(), "UNICODE\0", 8U) != 0))
            return {};
        uint32_t version = 0U;
        if (route == Route::Xmp
            || !detail::user_comment_has_utf16_bom(raw.subspan(8U))) {
            const auto cause = exif_version_diagnostic(source, &version);
            if (!cause.empty())
                return cause;
        }
        return user_comment_failure_name(
            detail::user_comment_view_failure(raw, version, little, nullptr));
    }

    std::string_view capture_scalar_failure(const Entry& entry) noexcept
    {
        const auto& v = entry.value;
        if (v.count == 0U)
            return "empty-count";
        if (entry.key.data.exif_tag.tag == 0x829DU) {
            if (v.count != 1U)
                return "wrong-count";
            if (v.kind == MetaValueKind::Scalar
                && v.elem_type == MetaElementType::URational) {
                if (!v.data.ur.denom)
                    return "zero-denominator";
                if (!v.data.ur.numer)
                    return "zero-numerator";
            }
        }
        if (entry.origin.wire_type.family == WireFamily::Tiff
            && entry.origin.wire_type.code
                   != (entry.key.data.exif_tag.tag == 0x829DU ? 5U : 3U))
            return "wire-type";
        return {};
    }

    void append_value_failure_diagnostic(const MetaStore& source,
                                         const PrepareTransferRequest& request,
                                         const TransferPropertyReport& report,
                                         std::string* message) noexcept
    {
        if (request.max_omission_details == 0U)
            return;
        constexpr size_t kDiagnosticScanLimit = 64U * 1024U;
        const auto entries                    = source.entries();
        for (const TransferPropertyOmission& item : report.details) {
            if (item.retained_elsewhere
                || (item.route != Route::Exif && item.route != Route::Xmp)
                || item.source_entry >= entries.size())
                continue;
            const Entry& entry = entries[item.source_entry];
            if (entry.key.kind != MetaKeyKind::ExifTag)
                continue;
            const auto& key = entry.key.data.exif_tag;
            if (item.reason == Reason::Unmapped && key.tag == 0xa005U
                && text(source, key.ifd) == "ifd0") {
                message->append(" [exif interop-pointer 0xa005 wrong-ifd]");
                return;
            }
            if ((item.reason != Reason::Invalid
                 && item.reason != Reason::Unrepresentable)
                || text(source, key.ifd) != "exififd")
                continue;

            const bool structured = detail::structured_capture_tag(key.tag);
            std::string_view field;
            if (structured)
                field = "structured exif";
            else if (key.tag == 0x9286U)
                field = "exif user-comment";
            else if (key.tag == detail::kLearningOptOutInTag)
                field = "exif learning-opt-out-in";
            else if (key.tag == 0x829DU)
                field = "exif f-number";
            else if (key.tag == 0x8827U)
                field = "exif sensitivity";
            else
                continue;

            std::string_view cause;
            // find_all omits deleted entries. Only report a duplicate if
            // the failing source still has multiple live representations.
            if (!structured
                && source.find_all(make_exif_tag_key_view("exififd", key.tag))
                           .size()
                       > 1U) {
                cause = "duplicate";
            } else if (any(entry.flags,
                           EntryFlags::Unreadable | EntryFlags::Truncated)) {
                cause = "incomplete";
            } else if (entry.value.kind == MetaValueKind::Bytes
                       && (entry.value.count > kDiagnosticScanLimit
                           || entry.value.data.span.size
                                  > kDiagnosticScanLimit)) {
                return;
            } else if (structured) {
                auto failure = detail::structured_capture_value_failure(
                    source.arena(), key.tag, entry.value, entry.flags);
                if (failure == detail::StructuredCaptureFailure::ValueType
                    && entry.origin.wire_type.family == WireFamily::Tiff
                    && entry.origin.wire_type.code != 7U)
                    failure = detail::StructuredCaptureFailure::WrongWireType;
                cause = structured_failure_name(failure);
            } else if (key.tag == 0x829DU || key.tag == 0x8827U) {
                cause = capture_scalar_failure(entry);
            } else if (entry.origin.wire_type.family == WireFamily::Tiff
                       && entry.origin.wire_type.code != 7U) {
                cause = "wire-type";
            } else if (key.tag == detail::kLearningOptOutInTag) {
                cause = learning_opt_out_in_failure_name(
                    detail::learning_opt_out_in_value_failure(source.arena(),
                                                              entry.value,
                                                              entry.flags));
            } else {
                cause = comment_failure(source, entry, item.route);
            }
            // At most one sampled payload is rechecked, even when its
            // shape alone cannot explain the omission.
            if (cause.empty())
                return;
            message->append(" [");
            message->append(field);
            message->append(" 0x");
            append_number(message, key.tag, 16);
            message->push_back(' ');
            message->append(cause);
            message->push_back(']');
            return;
        }
    }

    std::string display_key(const MetaStore& store, const Entry& entry,
                            uint32_t position = 0U) noexcept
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
            if (position == 0U)
                append_display(&out,
                               text(store, data.xmp_property.property_path));
            else {
                const auto path = text(store, data.xmp_property.property_path);
                append_display(&out, path.substr(0U, path.rfind('[')));
                out += '[';
                append_number(&out, position);
                out += ']';
            }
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

    // These primary-image fields have encoder-owned counterparts. Page data,
    // offsets and storage bytes are outside the projection contract.
    struct ImageFact final {
        uint16_t tag;
        std::string_view name;
        std::string_view alias;
    };
    constexpr ImageFact kTiffFacts[]
        = { { 0x0100U, "ImageWidth", {} },
            { 0x0101U, "ImageLength", "ImageHeight" },
            { 0x0102U, "BitsPerSample", {} },
            { 0x0103U, "Compression", {} },
            { 0x0106U, "PhotometricInterpretation", {} },
            { 0x0112U, "Orientation", {} },
            { 0x0115U, "SamplesPerPixel", {} },
            { 0x011CU, "PlanarConfiguration", {} },
            { 0x0153U, "SampleFormat", {} },
            { 0x0212U, "YCbCrSubSampling", {} },
            { 0x0213U, "YCbCrPositioning", {} } };
    constexpr ImageFact kExifFacts[]
        = { { 0xA001U, "ColorSpace", {} },
            { 0xA002U, "PixelXDimension", "ExifImageWidth" },
            { 0xA003U, "PixelYDimension", "ExifImageHeight" } };

    uint16_t image_fact(const MetaStore& store, const Entry& entry) noexcept
    {
        std::span<const ImageFact> facts;
        if (entry.key.kind == MetaKeyKind::ExifTag) {
            const auto& key = entry.key.data.exif_tag;
            const auto ifd  = text(store, key.ifd);
            if (ifd == "ifd0")
                facts = kTiffFacts;
            else if (ifd == "exififd")
                facts = kExifFacts;
            for (const ImageFact& fact : facts) {
                if (fact.tag == key.tag)
                    return key.tag;
            }
        } else if (entry.key.kind == MetaKeyKind::XmpProperty) {
            const auto& key = entry.key.data.xmp_property;
            const auto ns   = text(store, key.schema_ns);
            if (ns == "http://ns.adobe.com/tiff/1.0/")
                facts = kTiffFacts;
            else if (ns == "http://ns.adobe.com/exif/1.0/")
                facts = kExifFacts;
            const auto path = text(store, key.property_path);
            for (const ImageFact& fact : facts) {
                if (path == fact.name
                    || (!fact.alias.empty() && path == fact.alias))
                    return fact.tag;
            }
        }
        return 0U;
    }

    bool same_image_fact(const MetaStore& source, const Entry& original,
                         const MetaStore& store,
                         const Entry& generated) noexcept
    {
        const MetaValue& a = original.value;
        const MetaValue& b = generated.value;
        if (b.kind == MetaValueKind::Array) {
            if (a.kind != b.kind || a.elem_type != b.elem_type
                || a.count != b.count)
                return false;
            const auto x = source.arena().span(a.data.span);
            const auto y = store.arena().span(b.data.span);
            return !x.empty() && x.size() == y.size()
                   && std::equal(x.begin(), x.end(), y.begin());
        }
        if (b.kind != MetaValueKind::Scalar)
            return false;
        if (a.kind == MetaValueKind::Text
            && original.key.kind == MetaKeyKind::XmpProperty) {
            const std::string_view digits = text(source, a.data.span);
            if (digits.empty())
                return false;
            uint64_t value    = 0U;
            const char* end   = digits.data() + digits.size();
            const auto parsed = std::from_chars(digits.data(), end, value);
            return parsed.ec == std::errc {} && parsed.ptr == end
                   && value == b.data.u64;
        }
        return a.kind == MetaValueKind::Scalar && a.count == 1U
               && (a.elem_type == MetaElementType::U8
                   || a.elem_type == MetaElementType::U16
                   || a.elem_type == MetaElementType::U32
                   || a.elem_type == MetaElementType::U64)
               && a.data.u64 == b.data.u64;
    }

    void record_change(TransferPropertyReport& report, uint32_t limit,
                       const MetaStore& source, EntryId id, Route route,
                       Reason reason, bool retained,
                       uint32_t position = 0U) noexcept
    {
        if (reason != Reason::Reindexed) {
            ++report.omitted;
            if (reason == Reason::TargetImage
                || reason == Reason::TargetOverride) {
                ++report.target_image;
                ++report.filtered;
            } else if (reason == Reason::Filtered) {
                ++report.filtered;
            }
            if (retained)
                ++report.retained_elsewhere;
        }
        if (report.details.size() >= limit) {
            report.truncated = true;
            return;
        }
        TransferPropertyOmission item;
        item.source_entry       = id;
        item.route              = route;
        item.reason             = reason;
        item.retained_elsewhere = retained;
        const Entry& entry      = source.entries()[id];
        item.key                = display_key(source, entry);
        if (position != 0U)
            item.output_key = display_key(source, entry, position);
        report.details.push_back(std::move(item));
    }

    void report_image_facts(const detail::TransferProjectionTrace& trace,
                            const MetaStore& source, const MetaStore& store,
                            const PrepareTransferRequest& request,
                            TransferPropertyReport& report) noexcept
    {
        const bool native
            = request.include_exif_app1
              && request.target_format != TransferTargetFormat::Bmp
              && request.target_format != TransferTargetFormat::Netpbm;
        const bool portable = request.include_xmp_app1 && request.xmp_portable;
        for (const EntryId id : trace.image_ids) {
            const Entry& original = source.entries()[id];
            const bool exif       = original.key.kind == MetaKeyKind::ExifTag;
            const bool to_exif    = exif && native;
            const bool to_xmp     = portable
                                && (exif ? request.xmp_project_exif
                                         : request.xmp_include_existing);
            if (!to_exif && !to_xmp)
                continue;
            const uint16_t tag = image_fact(source, original);
            if (tag == 0U) {
                if (to_xmp && original.key.kind == MetaKeyKind::XmpProperty) {
                    const auto& key = original.key.data.xmp_property;
                    if (detail::image_bound_xmp(text(source, key.schema_ns),
                                                text(source,
                                                     key.property_path))) {
                        const bool selected
                            = request.xmp_existing_namespace_policy
                              == XmpExistingNamespacePolicy::PreserveCustom;
                        record_change(report, request.max_omission_details,
                                      source, id, Route::Xmp,
                                      selected ? Reason::TargetImage
                                               : Reason::Filtered,
                                      false);
                        ++report.affected_entries;
                    }
                }
                continue;
            }
            // This range contains only fields synthesized by the target
            // encoder. It is bounded by the target spec, not the input size.
            size_t slot = trace.target_begin;
            while (slot < trace.target_end
                   && store.entries()[slot].key.data.exif_tag.tag != tag)
                ++slot;
            const bool same = slot < trace.target_end
                              && same_image_fact(source, original, store,
                                                 store.entries()[slot]);
            const bool native_written = slot < trace.target_end
                                        && trace.native_exif
                                        && represented(trace.native[slot]);
            const bool portable_written = slot < trace.target_end
                                          && request.xmp_project_exif
                                          && !trace.portable.empty()
                                          && represented(trace.portable[slot]);
            const bool lost_exif = to_exif && !(same && native_written);
            const bool lost_xmp  = to_xmp && !(same && portable_written);
            if (lost_exif)
                record_change(report, request.max_omission_details, source, id,
                              Route::Exif,
                              native_written ? Reason::TargetOverride
                                             : Reason::TargetImage,
                              to_xmp && !lost_xmp);
            if (lost_xmp)
                record_change(report, request.max_omission_details, source, id,
                              Route::Xmp,
                              portable_written ? Reason::TargetOverride
                                               : Reason::TargetImage,
                              to_exif && !lost_exif);
            if (lost_exif || lost_xmp)
                ++report.affected_entries;
        }
    }
}  // namespace

// The Nikon reader exposes some *outer* TIFF rows under a second key.
// Match the row identity and its complete scalar encoding. A real private
// record or a compatibility value has no such owner.
bool
detail::nikon_preview_alias(const MetaStore& store, const Entry& alias) noexcept
{
    constexpr auto unusable = EntryFlags::Deleted | EntryFlags::Dirty
                              | EntryFlags::Truncated | EntryFlags::Unreadable;
    if (alias.key.kind != MetaKeyKind::ExifTag
        || !any(alias.flags, EntryFlags::Derived) || any(alias.flags, unusable)
        || alias.origin.wire_type.family != WireFamily::Tiff
        || alias.origin.wire_count != 1U
        || alias.origin.block >= store.block_count()
        || alias.origin.maker_note_offset != 0U || alias.maker_note_record != 0U
        || alias.value.kind != MetaValueKind::Scalar
        || alias.value.count != 1U) {
        return false;
    }
    const auto& key = alias.key.data.exif_tag;
    const auto ifd  = text(store, key.ifd);
    if (ifd != "mk_nikon_preview_0"
        || store.find_all(make_exif_tag_key_view(ifd, key.tag)).size() != 1U)
        return false;

    // YCbCrPositioning can occur in both directories. The reader mirrors
    // the primary row first, falling back to the thumbnail if it is absent.
    auto ids = key.tag == 0x0213U
                   ? store.find_all(make_exif_tag_key_view("ifd0", key.tag))
                   : std::span<const EntryId> {};
    if (ids.empty())
        ids = store.find_all(make_exif_tag_key_view("ifd1", key.tag));
    if (ids.size() != 1U)
        return false;

    const Entry& owner = store.entry(ids.front());
    if (any(owner.flags, unusable | EntryFlags::Derived)
        || owner.origin.block != alias.origin.block
        || owner.origin.order_in_block != alias.origin.order_in_block
        || owner.origin.wire_type.family != WireFamily::Tiff
        || owner.origin.wire_type.code != alias.origin.wire_type.code
        || owner.origin.wire_count != 1U || owner.origin.maker_note_offset != 0U
        || owner.maker_note_record != 0U
        || owner.value.kind != MetaValueKind::Scalar || owner.value.count != 1U
        || owner.value.elem_type != alias.value.elem_type) {
        return false;
    }
    const auto& value = alias.value;
    const auto wire   = alias.origin.wire_type.code;
    switch (key.tag) {
    case 0x0103U:  // Compression
    case 0x0128U:  // ResolutionUnit
    case 0x0213U:  // YCbCrPositioning
        return wire == 3U && value.elem_type == MetaElementType::U16
               && value.data.u64 > 0U && value.data.u64 <= UINT16_MAX
               && (key.tag != 0x0213U || value.data.u64 <= 2U)
               && (key.tag != 0x0128U || value.data.u64 <= 3U)
               && value.data.u64 == owner.value.data.u64;
    case 0x011AU:  // XResolution
    case 0x011BU:  // YResolution
        return wire == 5U && value.elem_type == MetaElementType::URational
               && value.data.ur.numer != 0U && value.data.ur.denom != 0U
               && value.data.ur.numer == owner.value.data.ur.numer
               && value.data.ur.denom == owner.value.data.ur.denom;
    case 0x0201U:  // JPEGInterchangeFormat
    case 0x0202U:  // JPEGInterchangeFormatLength
        return wire == 4U && value.elem_type == MetaElementType::U32
               && value.data.u64 > 0U && value.data.u64 <= UINT32_MAX
               && value.data.u64 == owner.value.data.u64;
    default: return false;
    }
}

bool
detail::TransferProjectionTrace::finish(
    const MetaStore& source, const MetaStore& store,
    const PrepareTransferRequest& request,
    PrepareTransferResult* result) const noexcept
{
    if (request.loss_policy == TransferLossPolicy::Ignore)
        return true;
    bool unretained    = false;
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
        const EntryId id = copied ? source_ids[i] : static_cast<EntryId>(i);
        if (exif
            && (structural_entry(store, entry)
                || (any(entry.flags, EntryFlags::Derived)
                    && nikon_preview_alias(source, source.entry(id)))))
            continue;
        const bool iptc            = kind == MetaKeyKind::IptcDataset;
        const bool native_selected = !native.empty()
                                     && ((native_exif && exif)
                                         || (native_iptc && iptc));
        const bool portable_selected = !portable.empty()
                                       && ((exif && request.xmp_project_exif)
                                           || (iptc && request.xmp_project_iptc)
                                           || (kind == MetaKeyKind::XmpProperty
                                               && request.xmp_include_existing));
        const bool retained = (iptc && matching_iptc_copy)
                              || (native_selected && represented(native[i]))
                              || (portable_selected && represented(portable[i]))
                              || (!exr.empty() && represented(exr[i]));
        const uint64_t before = report.omitted;
        const uint64_t filtered_before = report.filtered;
        if (!exr.empty() && !represented(exr[i]))
            record_change(report, request.max_omission_details, source, id,
                          Route::Exr, omission_reason(exr[i]), false);
        if (iptc && iptc_unavailable)
            record_change(report, request.max_omission_details, source, id,
                          Route::Iptc, Reason::Unrepresentable, false);
        if (native_selected && !represented(native[i]))
            record_change(report, request.max_omission_details, source, id,
                          exif ? Route::Exif : Route::Iptc,
                          omission_reason(native[i]), retained);
        if (portable_selected && !represented(portable[i]))
            record_change(report, request.max_omission_details, source, id,
                          Route::Xmp, omission_reason(portable[i]), retained);
        if (report.omitted != before) {
            ++report.affected_entries;
            // A filtered omission can itself be retained elsewhere. Compare
            // counts for this entry before moving to the next source value.
            if (!retained
                && report.omitted - before > report.filtered - filtered_before)
                unretained = true;
        }
    }
    report_image_facts(*this, source, store, request, report);
    // A flat XMP item is emitted once, and has no native projection. Keep
    // the bounded remap sample separate from counts and prioritize losses.
    report.reindexed = indices.total;
    report.affected_entries += indices.total;
    if (indices.total > indices.details.size())
        report.truncated = true;
    for (const auto& change : indices.details) {
        if (change.entry >= count)
            continue;
        const EntryId id = copied ? source_ids[change.entry] : change.entry;
        record_change(report, request.max_omission_details, source, id,
                      Route::Xmp, Reason::Reindexed, false,
                      change.output_index);
    }
    if (!report.omitted && !report.reindexed)
        return true;
    // One bounded aggregate warning, even if every source entry was dropped.
    // Existing serializer warnings already cover unsuccessful carrier builds.
    if (result->warnings == 0U)
        ++result->warnings;
    if (!result->message.empty())
        result->message += ". ";
    result->message += "metadata omissions=" + std::to_string(report.omitted);
    if (report.reindexed)
        result->message += " reindexed=" + std::to_string(report.reindexed);
    for (size_t i = 0; i < std::min<size_t>(report.details.size(), 4U); ++i) {
        const auto& item = report.details[i];
        result->message += " [";
        result->message += transfer_property_route_name(item.route);
        result->message += ' ';
        result->message += item.key;
        result->message += ' ';
        result->message += transfer_omission_reason_name(item.reason);
        if (!item.output_key.empty())
            result->message += " to " + item.output_key;
        result->message += ']';
    }
    const bool exact = request.loss_policy == TransferLossPolicy::Exact;
    if ((request.loss_policy == TransferLossPolicy::Preserve && unretained)
        || ((request.loss_policy == TransferLossPolicy::Strict || exact)
            && report.omitted > report.filtered)
        || (exact && (report.target_image || report.reindexed))) {
        append_value_failure_diagnostic(source, request, report,
                                        &result->message);
        result->status = TransferStatus::Unsupported;
        result->code   = PrepareTransferCode::PropertyLoss;
        ++result->errors;
        return false;
    }
    return true;
}
}  // namespace openmeta
