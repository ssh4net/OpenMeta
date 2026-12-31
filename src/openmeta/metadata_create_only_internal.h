// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/metadata_transfer.h"

namespace openmeta::detail {

// Borrow every COM payload of the primary image, including empty markers
// and markers between scans. The ordinary metadata reader stops at SOS.
TransferStatus
collect_jpeg_comments(
    std::span<const std::byte> input,
    std::vector<std::span<const std::byte>>* comments) noexcept;

// Only the create-only editor may select this path. It validates new region
// coordinates against the input and checks the raster and metadata on readback.
// Keep the image's own RDF subject, frame properties and JPEG APP11 data.
PrepareTransferResult
prepare_create_only_snapshot(const TransferSourceSnapshot& snapshot,
                             const PrepareTransferRequest& request,
                             PreparedTransferBundle* out_bundle) noexcept;

// Use one sized buffer for the complete replacement. Source ranges in the
// plan borrow the original pixels until the last write.
TransferStatus
apply_create_only_packet_edit(std::span<const std::byte> input,
                              const PreparedTransferBundle& bundle,
                              std::vector<std::byte>* staged) noexcept;

bool
verify_jp2_metadata_edit(std::span<const std::byte> input,
                         std::span<const std::byte> output, bool changed_exif,
                         bool changed_xmp) noexcept;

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
