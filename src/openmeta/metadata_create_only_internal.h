// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "metadata_creation_wire_internal.h"
#include "openmeta/metadata_editing.h"
#include "openmeta/metadata_transfer.h"

namespace openmeta::detail {

// GeoJP2 boxes carry an independent mapping TIFF. The editor preserves
// them byte-for-byte and reads the photographic metadata separately.
ReadTransferSourceSnapshotBytesResult
read_named_edit_snapshot(std::span<const std::byte> bytes,
                         const ReadTransferSourceSnapshotOptions& options,
                         TransferTargetFormat format) noexcept;

// Borrow every COM payload of the primary image, including empty markers
// and markers between scans. The ordinary metadata reader stops at SOS.
TransferStatus
collect_jpeg_comments(
    std::span<const std::byte> input,
    std::vector<std::span<const std::byte>>* comments) noexcept;

// Edit only primary-image COM segments and the sizes and offsets of any
// dependent MPF entries. The caller has already framed the new comments.
TransferStatus
rewrite_jpeg_comments(std::span<const std::byte> input,
                      std::span<const std::byte> frames, bool keep_existing,
                      std::vector<std::byte>* output) noexcept;

// Only same-image named editors may select this path. It validates new region
// coordinates against the input and checks the raster and metadata on readback.
// Keep the image's own RDF subject, frame properties and JPEG APP11 data.
PrepareTransferResult
prepare_create_only_snapshot(const TransferSourceSnapshot& snapshot,
                             const PrepareTransferRequest& request,
                             PreparedTransferBundle* out_bundle) noexcept;

// An indexed edit must respect the filters applied before XMP projection.
bool
psd_xmp_would_be_filtered(const MetaStore& store) noexcept;

// Change selected RDF roots in a JPEG, JP2 or PSD packet, or a linked JPEG pair.
// The reader hides the wire link and may ignore unrelated extension groups.
TransferStatus
prepare_indexed_xmp(std::span<const std::byte> input,
                    const TransferSourceSnapshot& source,
                    std::span<const MetadataTypedEditingOperation> operations,
                    const MetaStore& merged,
                    std::span<const XmpNamespacePrefix> prefixes,
                    bool remove_packet,
                    PreparedTransferBundle* bundle) noexcept;

bool
verify_indexed_xmp(std::span<const std::byte> staged,
                   const ReadTransferSourceSnapshotBytesResult& after,
                   const PreparedTransferBundle& bundle,
                   bool remove_packet) noexcept;

// Use one sized buffer for the complete replacement. Source ranges in the
// plan borrow the original pixels until the last write.
TransferStatus
apply_create_only_packet_edit(std::span<const std::byte> input,
                              const PreparedTransferBundle& bundle,
                              std::vector<std::byte>* staged,
                              NamedCarrierRemovals removed = {}) noexcept;

bool
verify_jp2_metadata_edit(std::span<const std::byte> input,
                         std::span<const std::byte> output, bool changed_exif,
                         bool changed_xmp,
                         NamedCarrierRemovals removed = {}) noexcept;

// The JPEG edit plan can relocate an MP Index even when only XMP changes.
// Retain the exact replacement bytes and their original position for readback.
struct JpegMpfRewrite final {
    size_t input_offset = 0U;
    std::vector<std::byte> table;
};

EmitTransferResult
apply_jpeg_edit_with_mpf(std::span<const std::byte> input,
                         const PreparedTransferBundle& bundle,
                         const JpegEditPlan& plan,
                         std::vector<std::byte>* output,
                         JpegMpfRewrite* mpf) noexcept;

}  // namespace openmeta::detail
