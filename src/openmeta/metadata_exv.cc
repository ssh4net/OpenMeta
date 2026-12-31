// SPDX-License-Identifier: Apache-2.0

#include "openmeta/metadata_create_only.h"

#include "metadata_create_only_internal.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

namespace openmeta {
namespace {

    constexpr uint64_t kMaxExvBytes       = 64ULL * 1024ULL * 1024ULL;
    constexpr uint64_t kMaxExvMarkerBytes = kMaxExvBytes - 9U;

}  // namespace

MetadataCreateOnlyResult
create_metadata_exv(std::span<const MetadataAssignment> fields,
                    std::vector<std::byte>* output,
                    const MetadataNamedOptions& options) noexcept
{
    MetadataCreateOnlyResult result;
    if (!output) {
        result.status = MetadataCreateOnlyStatus::NullOutput;
        return result;
    }

    MetaStore requested;
    result.named = create_named_metadata(fields, &requested, options);
    if (!result.named.ok()) {
        result.status       = MetadataCreateOnlyStatus::NamedCreationFailed;
        result.failed_field = result.named.failed_field;
        return result;
    }
    if (fields.empty()) {
        result.status          = MetadataCreateOnlyStatus::IncompatibleMetadata;
        result.transfer_status = TransferStatus::InvalidArgument;
        return result;
    }

    std::vector<std::span<const std::byte>> comments;
    comments.reserve(requested.entries().size());
    bool has_exif = false;
    bool has_xmp  = false;
    bool has_iptc = false;
    for (const Entry& entry : requested.entries()) {
        if (entry.key.kind == MetaKeyKind::Comment) {
            if (entry.value.kind != MetaValueKind::Text) {
                result.status = MetadataCreateOnlyStatus::IncompatibleMetadata;
                result.transfer_status = TransferStatus::Unsupported;
                return result;
            }
            comments.push_back(requested.arena().span(entry.value.data.span));
            continue;
        }
        if (entry.key.kind == MetaKeyKind::ExifTag) {
            has_exif = true;
        } else if (entry.key.kind == MetaKeyKind::IptcDataset) {
            has_iptc = true;
        } else if (entry.key.kind == MetaKeyKind::XmpProperty) {
            has_xmp = true;
        } else {
            result.status = MetadataCreateOnlyStatus::IncompatibleMetadata;
            result.transfer_status = TransferStatus::Unsupported;
            return result;
        }
    }

    TransferSourceSnapshot snapshot;
    snapshot.store = std::move(requested);
    PrepareTransferRequest request;
    request.target_format        = TransferTargetFormat::Jpeg;
    request.include_exif_app1    = has_exif;
    request.include_xmp_app1     = has_xmp;
    request.include_icc_app2     = false;
    request.include_iptc_app13   = has_iptc;
    request.xmp_project_exif     = false;
    request.xmp_project_iptc     = false;
    request.xmp_include_existing = true;
    request.xmp_existing_namespace_policy
        = XmpExistingNamespacePolicy::PreserveCustom;
    request.xmp_existing_standard_namespace_policy
        = XmpExistingStandardNamespacePolicy::PreserveAll;
    request.loss_policy = TransferLossPolicy::Preserve;
    if (has_xmp) {
        request.jpeg_extended_xmp_max_bytes = static_cast<uint32_t>(
            std::min<uint64_t>(kMaxJpegExtendedXmpBytes,
                               options.max_text_bytes));
        request.xmp_preferred_prefixes.assign(options.xmp_namespaces.begin(),
                                              options.xmp_namespaces.end());
    }
    for (const Entry& entry : snapshot.store.entries()) {
        if (entry.key.kind != MetaKeyKind::ExifTag
            || entry.key.data.exif_tag.tag != 0x0112U) {
            continue;
        }
        const std::span<const std::byte> ifd = snapshot.store.arena().span(
            entry.key.data.exif_tag.ifd);
        if (ifd.size() == 4U && std::memcmp(ifd.data(), "ifd0", 4U) == 0) {
            request.target_image_spec.has_orientation = true;
            request.target_image_spec.orientation     = static_cast<uint16_t>(
                entry.value.data.u64);
        }
    }

    PreparedTransferBundle bundle;
    const PrepareTransferResult prepared
        = detail::prepare_create_only_snapshot(snapshot, request, &bundle);
    result.transfer_status = prepared.status;
    if (prepared.status != TransferStatus::Ok || prepared.errors != 0U
        || prepared.warnings != 0U || prepared.xmp_text_sanitized
        || prepared.property_report.truncated) {
        result.status = MetadataCreateOnlyStatus::PreparationFailed;
        if (prepared.status == TransferStatus::Ok) {
            result.transfer_status = prepared.errors != 0U
                                         ? TransferStatus::InternalError
                                         : TransferStatus::Unsupported;
        }
        return result;
    }

    bool wrote_exif = false;
    bool wrote_xmp  = false;
    bool wrote_iptc = false;
    for (const PreparedTransferBlock& block : bundle.blocks) {
        if (block.route == "jpeg:app1-exif")
            wrote_exif = true;
        else if (block.route == "jpeg:app1-xmp")
            wrote_xmp = true;
        else if (block.route == "jpeg:app13-iptc")
            wrote_iptc = true;
        else {
            result.status = MetadataCreateOnlyStatus::IncompatibleMetadata;
            result.transfer_status = TransferStatus::Unsupported;
            return result;
        }
    }
    if (wrote_exif != has_exif || wrote_xmp != has_xmp || wrote_iptc != has_iptc
        || (bundle.blocks.empty() && comments.empty())) {
        result.status          = MetadataCreateOnlyStatus::PreparationFailed;
        result.transfer_status = TransferStatus::Unsupported;
        return result;
    }
    bundle.blocks.reserve(bundle.blocks.size() + comments.size());
    for (const std::span<const std::byte> comment : comments) {
        if (comment.size() > kMetadataJpegCommentMaxBytes) {
            result.status = MetadataCreateOnlyStatus::PreparationFailed;
            result.transfer_status = TransferStatus::LimitExceeded;
            return result;
        }
        PreparedTransferBlock block;
        block.order = static_cast<uint32_t>(bundle.blocks.size());
        block.route = "jpeg:com";
        block.payload.assign(comment.begin(), comment.end());
        bundle.blocks.push_back(std::move(block));
    }

    uint64_t marker_bytes = 0U;
    for (const PreparedTransferBlock& block : bundle.blocks) {
        if (block.payload.size() > kMetadataJpegCommentMaxBytes
            || marker_bytes > kMaxExvMarkerBytes - 4U
            || block.payload.size() > kMaxExvMarkerBytes - marker_bytes - 4U) {
            result.status = MetadataCreateOnlyStatus::PreparationFailed;
            result.transfer_status = TransferStatus::LimitExceeded;
            return result;
        }
        marker_bytes += static_cast<uint64_t>(block.payload.size()) + 4U;
    }

    constexpr std::array<std::byte, 7U> signature = {
        std::byte { 0xFFU }, std::byte { 0x01U }, std::byte { 'E' },
        std::byte { 'x' },   std::byte { 'i' },   std::byte { 'v' },
        std::byte { '2' },
    };
    constexpr std::array<std::byte, 2U> eoi = {
        std::byte { 0xFFU },
        std::byte { 0xD9U },
    };
    const size_t marker_size = static_cast<size_t>(marker_bytes);
    const size_t total_size  = signature.size() + marker_size + eoi.size();
    if (total_size > kMaxExvBytes) {
        result.status          = MetadataCreateOnlyStatus::PreparationFailed;
        result.transfer_status = TransferStatus::LimitExceeded;
        return result;
    }
    std::vector<std::byte> staged(total_size);
    std::copy(signature.begin(), signature.end(), staged.begin());
    SpanTransferByteWriter writer(
        std::span<std::byte>(staged).subspan(signature.size(), marker_size));
    const EmitTransferResult written = write_prepared_bundle_jpeg(bundle,
                                                                  writer);
    result.transfer_status           = written.status;
    if (written.status != TransferStatus::Ok || written.errors != 0U
        || written.emitted != bundle.blocks.size()
        || writer.bytes_written() != marker_size) {
        result.status = MetadataCreateOnlyStatus::PreparationFailed;
        if (written.status == TransferStatus::Ok)
            result.transfer_status = TransferStatus::InternalError;
        return result;
    }
    std::copy(eoi.begin(), eoi.end(), staged.end() - eoi.size());
    *output        = std::move(staged);
    result.created = result.named.entries_created;
    return result;
}

}  // namespace openmeta
