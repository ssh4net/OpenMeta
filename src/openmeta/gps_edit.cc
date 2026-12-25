// SPDX-License-Identifier: Apache-2.0

#include "container_edit_scan_internal.h"
#include "gps_edit_internal.h"

#include "openmeta/exif_tiff_serialize.h"
#include "openmeta/meta_edit.h"
#include "openmeta/metadata_creation.h"
#include "openmeta/metadata_translation.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace openmeta {

const char*
gps_edit_status_name(GpsEditStatus status) noexcept
{
    switch (status) {
    case GpsEditStatus::Ok: return "ok";
    case GpsEditStatus::InvalidArgument: return "invalid_argument";
    case GpsEditStatus::Unsupported: return "unsupported";
    case GpsEditStatus::Malformed: return "malformed";
    case GpsEditStatus::LimitExceeded: return "limit_exceeded";
    case GpsEditStatus::XmpConflict: return "xmp_conflict";
    case GpsEditStatus::OpenFailed: return "open_failed";
    case GpsEditStatus::OutputExists: return "output_exists";
    case GpsEditStatus::WriteFailed: return "write_failed";
    case GpsEditStatus::UnsafeTarget: return "unsafe_target";
    case GpsEditStatus::InternalError: return "internal_error";
    }
    return "unknown";
}

namespace gps_edit_internal {

    static bool valid_action(GpsEditAction action) noexcept
    {
        return action == GpsEditAction::Keep || action == GpsEditAction::Set
               || action == GpsEditAction::Remove;
    }

    static std::string_view view(const MetaStore& store, ByteSpan span) noexcept
    {
        const auto bytes = store.arena().span(span);
        return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
    }

    static bool read_created_properties(const MetaStore& store, Values* values)
    {
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::XmpProperty
                || entry.value.kind != MetaValueKind::Text) {
                return false;
            }
            const auto path   = view(store,
                                     entry.key.data.xmp_property.property_path);
            const auto member = std::find(kProperties.begin(),
                                          kProperties.end(), path);
            if (member == kProperties.end()) {
                return false;
            }
            const auto index    = static_cast<size_t>(member
                                                      - kProperties.begin());
            values->text[index] = view(store, entry.value.data.span);
        }
        return true;
    }

    bool prepare_values(const GpsPositionEdit& edit,
                        std::span<const std::byte> version, Values* values,
                        GpsPositionEditResult* result)
    {
        if (!valid_action(edit.position) || !valid_action(edit.altitude)
            || (edit.position == GpsEditAction::Keep
                && edit.altitude == GpsEditAction::Keep)
            || (edit.xmp_policy != GpsXmpPolicy::FailOnConflict
                && edit.xmp_policy != GpsXmpPolicy::SyncExisting
                && edit.xmp_policy != GpsXmpPolicy::PreserveExisting)) {
            result->status  = GpsEditStatus::InvalidArgument;
            result->message = "invalid or empty GPS position edit";
            return false;
        }

        using Kind = MetadataCreationFieldKind;
        std::array<MetadataCreationField, 3> fields {};
        size_t n = 0U;
        if (edit.position == GpsEditAction::Set) {
            fields[n++] = make_metadata_creation_angle(Kind::GpsLatitude,
                                                       edit.latitude_deg,
                                                       edit.second_decimals);
            fields[n++] = make_metadata_creation_angle(Kind::GpsLongitude,
                                                       edit.longitude_deg,
                                                       edit.second_decimals);
        } else if (edit.position == GpsEditAction::Remove) {
            values->removals = { 1U, 2U, 3U, 4U };
        }
        if (edit.altitude == GpsEditAction::Set) {
            fields[n++] = make_metadata_creation_altitude(
                edit.altitude_above_sea_level_m, edit.altitude_decimals);
        } else if (edit.altitude == GpsEditAction::Remove) {
            values->removals.push_back(5U);
            values->removals.push_back(6U);
        }
        if (n == 0U) {
            return true;
        }

        MetadataCreationRequest request;
        request.fields = std::span(fields).first(n);
        MetaStore source;
        const MetadataCreationResult created = create_metadata(request,
                                                               &source);
        if (created.status != MetadataCreationStatus::Ok) {
            result->status  = GpsEditStatus::InvalidArgument;
            result->message = "invalid GPS coordinate, altitude or precision";
            return false;
        }
        if (!read_created_properties(source, values)) {
            result->status  = GpsEditStatus::InternalError;
            result->message = "invalid GPS authoring result";
            return false;
        }
        if (!version.empty()) {
            // The destination version determines the meaning of AltitudeRef.
            // Supply only this context, never the other destination values.
            std::array<uint8_t, 4> bytes {};
            if (version.size() != bytes.size()) {
                result->status  = GpsEditStatus::Malformed;
                result->message = "invalid GPSVersionID size";
                return false;
            }
            std::memcpy(bytes.data(), version.data(), bytes.size());
            MetaEdit context;
            Entry entry;
            entry.key   = make_exif_tag_key(context.arena(), "gpsifd", 0U);
            entry.value = make_u8_array(context.arena(), bytes);
            context.add_entry(entry);
            source = commit(source, std::span<const MetaEdit>(&context, 1U));
            if (source.resource_limit_exceeded()) {
                result->status  = GpsEditStatus::LimitExceeded;
                result->message = "GPS version context exceeds resource limits";
                return false;
            }
        }

        MetaStore translated;
        const MetadataGpsTranslationResult gps
            = translate_xmp_gps_metadata(source, {}, &translated);
        if (gps.status != MetadataGpsTranslationStatus::Ok) {
            result->status
                = gps.status
                          == MetadataGpsTranslationStatus::UnsupportedGpsVersion
                      ? GpsEditStatus::Unsupported
                      : GpsEditStatus::InvalidArgument;
            result->message = metadata_gps_translation_status_name(gps.status);
            return false;
        }
        // Only GPSVersionID and the six position entries can be present.
        std::array<std::byte, 512> data {};
        const auto written = serialize_exif_tiff(translated, data);
        if (!written.ok() || written.written == 0U
            || written.entries_skipped != 0U) {
            result->status  = GpsEditStatus::InternalError;
            result->message = "could not serialize GPS EXIF payload";
            return false;
        }
        values->tiff.assign(data.begin(),
                            data.begin()
                                + static_cast<ptrdiff_t>(written.written));
        return true;
    }

    struct Carriers final {
        ContainerFormat format = ContainerFormat::Unknown;
        ContainerBlockRef exif;
        ContainerBlockRef xmp;
    };

    static std::span<const std::byte> payload(std::span<const std::byte> input,
                                              const ContainerBlockRef& ref)
    {
        return input.subspan(static_cast<size_t>(ref.data_offset),
                             static_cast<size_t>(ref.data_size));
    }

    static bool scan(std::span<const std::byte> input,
                     const GpsPositionEdit& edit, Carriers* carriers,
                     GpsPositionEditResult* result)
    {
        using Kind = ContainerBlockKind;
        const auto signature
            = std::string_view(reinterpret_cast<const char*>(input.data()),
                               input.size());
        // A CR2 has a valid TIFF prefix but its extended header includes a
        // separate raw IFD pointer. This editor handles ordinary TIFF only.
        if (signature.starts_with(
                std::string_view("II*\0\x10\0\0\0CR\x02\0", 12U))) {
            return fail(result, GpsEditStatus::Unsupported,
                        "GPS edits do not support CR2 targets");
        }
        if (signature.starts_with("II") || signature.starts_with("MM")) {
            carriers->format         = ContainerFormat::Tiff;
            carriers->exif.data_size = input.size();
            return true;
        }
        if (signature.starts_with("\xFF\xD8")) {
            carriers->format            = ContainerFormat::Jpeg;
            carriers->exif.outer_offset = 2U;
        } else if (signature.starts_with("\x89PNG\r\n\x1A\n")) {
            carriers->format            = ContainerFormat::Png;
            carriers->exif.outer_offset = 33U;
        } else {
            return fail(result, GpsEditStatus::Unsupported,
                        "expected JPEG, PNG or TIFF");
        }
        std::array<ContainerBlockRef, 32> local {};
        std::vector<ContainerBlockRef> expanded;
        std::span<ContainerBlockRef> blocks = local;
        auto scanned = detail::scan_editable_metadata(carriers->format, input,
                                                      blocks);
        if (scanned.status == ScanStatus::OutputTruncated
            && scanned.needed <= 4096U) {
            expanded.resize(scanned.needed);
            blocks  = expanded;
            scanned = detail::scan_editable_metadata(carriers->format, input,
                                                     blocks);
        }
        if (scanned.status == ScanStatus::OutputTruncated) {
            return fail(result, GpsEditStatus::LimitExceeded,
                        "too many metadata blocks");
        }
        if (scanned.status != ScanStatus::Ok) {
            return fail(result, GpsEditStatus::Malformed,
                        "invalid image framing");
        }
        if (carriers->format == ContainerFormat::Png
            && !valid_png_crc(input.subspan(8U, 25U))) {
            return fail(result, GpsEditStatus::Malformed,
                        "invalid PNG header CRC");
        }
        if (carriers->format == ContainerFormat::Jpeg
            && signature.substr(2U).starts_with("\xFF\xE0")
            && input.size() >= 6U) {
            // Keep an initial JFIF APP0 immediately after SOI.
            carriers->exif.outer_offset
                = 4U + (std::to_integer<uint32_t>(input[4]) << 8U)
                  + std::to_integer<uint32_t>(input[5]);
        }

        for (const auto& ref : blocks.first(scanned.written)) {
            if (ref.kind == Kind::Jumbf || ref.kind == Kind::Mpf) {
                return fail(result, GpsEditStatus::Unsupported,
                            "GPS edits cannot relocate MPF or signed metadata");
            }
            if (edit.xmp_policy == GpsXmpPolicy::PreserveExisting
                && ref.kind != Kind::Exif) {
                continue;
            }
            if (ref.kind == Kind::XmpExtended
                || (ref.kind == Kind::Xmp
                    && (ref.chunking != BlockChunking::None
                        || ref.compression != BlockCompression::None))) {
                return fail(
                    result, GpsEditStatus::Unsupported,
                    "GPS synchronization requires a single uncompressed XMP packet");
            }
            if (ref.kind != Kind::Exif && ref.kind != Kind::Xmp) {
                continue;
            }
            auto& selected = ref.kind == Kind::Exif ? carriers->exif
                                                    : carriers->xmp;
            if (selected.outer_size || !ref.data_size) {
                return fail(result, GpsEditStatus::Malformed,
                            "empty or duplicate EXIF or XMP carrier");
            }
            if (ref.outer_size > 16U * 1024U * 1024U) {
                return fail(result, GpsEditStatus::LimitExceeded,
                            "metadata carrier exceeds 16 MiB");
            }
            if (carriers->format == ContainerFormat::Png
                && !valid_png_crc(
                    input.subspan(static_cast<size_t>(ref.outer_offset),
                                  static_cast<size_t>(ref.outer_size)))) {
                return fail(result, GpsEditStatus::Malformed,
                            "invalid metadata chunk CRC");
            }
            selected = ref;
        }
        return true;
    }

    struct Splice final {
        size_t start = 0U;
        size_t size  = 0U;
        std::vector<std::byte> bytes;
    };

    static bool assemble(std::span<const std::byte> input,
                         const Carriers& original, CarrierChanges& changes,
                         const GpsPositionEdit& edit,
                         std::vector<std::byte>* output,
                         GpsPositionEditResult* result)
    {
        const bool changed = !changes.tiff.empty() || !changes.xmp.empty();
        std::array<Splice, 2> edits {};
        size_t count = 0U;
        if (!changes.tiff.empty()) {
            auto& patch = edits[count++];
            patch.start = static_cast<size_t>(original.exif.outer_offset);
            patch.size  = static_cast<size_t>(original.exif.outer_size);
            if (original.format == ContainerFormat::Tiff) {
                patch.size  = input.size();
                patch.bytes = std::move(changes.tiff);
            } else if (!serialize_carrier(original.format,
                                          ContainerBlockKind::Exif, {},
                                          changes.tiff, &patch.bytes)) {
                return fail(result, GpsEditStatus::LimitExceeded,
                            "EXIF exceeds carrier capacity");
            }
        }
        if (!changes.xmp.empty()) {
            auto& patch = edits[count++];
            patch.start = static_cast<size_t>(original.xmp.outer_offset);
            patch.size  = static_cast<size_t>(original.xmp.outer_size);
            const size_t start
                = patch.start
                  + (original.format == ContainerFormat::Jpeg ? 4U : 8U);
            const auto prefix = input.subspan(
                start, static_cast<size_t>(original.xmp.data_offset) - start);
            if (!serialize_carrier(original.format, ContainerBlockKind::Xmp,
                                   prefix, changes.xmp, &patch.bytes)) {
                return fail(result, GpsEditStatus::LimitExceeded,
                            "XMP exceeds carrier capacity");
            }
            if (changes.fixed_exif_offset
                && patch.start < original.exif.outer_offset
                && patch.size != patch.bytes.size()) {
                return fail(
                    result, GpsEditStatus::Unsupported,
                    "resizing earlier XMP would relocate the EXIF payload");
            }
        }
        if (count == 2U && edits[1].start < edits[0].start) {
            std::swap(edits[0], edits[1]);
        }

        size_t total = input.size();
        size_t pos   = 0U;
        for (size_t i = 0; i < count; ++i) {
            const auto& patch = edits[i];
            if (patch.start < pos || patch.start > input.size()
                || patch.size > input.size() - patch.start) {
                return fail(result, GpsEditStatus::Malformed,
                            "invalid metadata ranges");
            }
            pos = patch.start + patch.size;
            total -= patch.size;
            if (patch.bytes.size() > SIZE_MAX - total) {
                return fail(result, GpsEditStatus::LimitExceeded,
                            "GPS output size overflow");
            }
            total += patch.bytes.size();
        }
        if ((edit.max_output_bytes && total > edit.max_output_bytes)
            || total > output->max_size()) {
            return fail(result, GpsEditStatus::LimitExceeded,
                        "GPS output exceeds size limit");
        }
        if (original.format == ContainerFormat::Tiff && count == 1U) {
            *output = std::move(edits[0].bytes);
        } else {
            std::vector<std::byte> staged;
            staged.reserve(total);
            pos = 0U;
            for (size_t i = 0; i < count; ++i) {
                const auto& patch = edits[i];
                const auto keep   = input.subspan(pos, patch.start - pos);
                staged.insert(staged.end(), keep.begin(), keep.end());
                staged.insert(staged.end(), patch.bytes.begin(),
                              patch.bytes.end());
                pos = patch.start + patch.size;
            }
            const auto tail = input.subspan(pos);
            staged.insert(staged.end(), tail.begin(), tail.end());
            *output = std::move(staged);
        }
        result->output_size = total;
        result->changed     = changed;
        return true;
    }

}  // namespace gps_edit_internal

GpsPositionEditResult
edit_gps_position(std::span<const std::byte> input, const GpsPositionEdit& edit,
                  std::vector<std::byte>* output)
{
    GpsPositionEditResult result;
    if (!output || input.empty()) {
        result.status  = GpsEditStatus::InvalidArgument;
        result.message = "GPS edit input and output are required";
        return result;
    }
    if (edit.max_file_bytes && input.size() > edit.max_file_bytes) {
        result.status  = GpsEditStatus::LimitExceeded;
        result.message = "GPS input exceeds size limit";
        return result;
    }
    gps_edit_internal::Carriers original;
    gps_edit_internal::CarrierChanges changes;
    if (gps_edit_internal::scan(input, edit, &original, &result)
        && gps_edit_internal::rewrite_tiff(
            gps_edit_internal::payload(input, original.exif), original.format,
            gps_edit_internal::payload(input, original.xmp), edit, &changes,
            &result)) {
        gps_edit_internal::assemble(input, original, changes, edit, output,
                                    &result);
    }
    return result;
}

}  // namespace openmeta
