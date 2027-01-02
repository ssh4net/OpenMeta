// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/api.h"
#include "openmeta/metadata_named.h"
#include "openmeta/metadata_transfer.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

/**
 * \file metadata_named_editing.h
 * \brief Transactional edits of named metadata groups.
 */

OPENMETA_PUBLIC_BEGIN
namespace openmeta {

inline constexpr uint32_t kMetadataNamedEditingContractVersion = 1U;

/// One mode applies to the entire request. Repeated names form one list.
/// A group includes native companions and, with synchronization enabled,
/// supported peers. At least one peer must exist to replace or remove it.
/// Replacing an IIM date without a time clears the previous time.
/// Synchronized removal of a time must include its date.
/// Appending requires agreement among all existing peer lists.
enum class MetadataNamedEditMode : uint8_t {
    Add,      ///< Require every selected group to be absent.
    Replace,  ///< Replace each existing group with the supplied values.
    Remove,   ///< Remove each existing group. Supply empty values.
    Append,  ///< Extend repeatable fields in order. An absent list starts empty.
};

enum class MetadataNamedEditStatus : uint8_t {
    Ok,
    NullOutput,
    UnsupportedFormat,
    InvalidRequest,
    InputReadFailed,
    UnsafeCarrier,
    IncompatibleMetadata,
    AlreadyExists,
    Missing,
    PreparationFailed,
    EditFailed,
    VerificationFailed,
};

struct MetadataNamedEditResult final {
    MetadataNamedEditStatus status = MetadataNamedEditStatus::Ok;
    /// Native entries inserted and retired, including generated companions.
    /// Each JPEG comment or PNG text chunk counts once. A replacement counts
    /// both sides. Both counts are zero on failure.
    uint32_t added   = 0U;
    uint32_t removed = 0U;
    /// Zero-based assignment index or kInvalidMetadataCreationFieldIndex
    /// for a failure that cannot be attributed to a single assignment.
    uint32_t failed_field = kInvalidMetadataCreationFieldIndex;
    MetadataNamedResult named;
    TransferStatus transfer_status = TransferStatus::Ok;

    bool ok() const noexcept { return status == MetadataNamedEditStatus::Ok; }
};

/// Edit EXIF, IPTC IIM and XMP in a finalized store. The input and output
/// may be the same store. Removed entries retain transfer deletion intent.
/// Image coordinates cannot be checked against encoded dimensions here.
/// To remove a structured XMP record supply the root name and an empty
/// value. A replacement must cover the existing record's children.
/// On failure the output store is unchanged.
MetadataNamedEditResult
edit_named_metadata(const MetaStore& input, MetadataNamedEditMode mode,
                    std::span<const MetadataAssignment> fields,
                    MetaStore* output,
                    const MetadataNamedOptions& options = {}) noexcept;

/// Edit JPEG, classic TIFF, PNG, still WebP, JP2 or PSD v1. Use this overload
/// for JPEG comments, PNG text and image-coordinate checks. Unselected
/// XMP on the same JPEG or JP2 can retain unverified image claims.
/// Check the encoded image before relying on them. JPEG XMP edits
/// support one complete linked Extended XMP group. A changed extension
/// receives a new packet identifier and chunk headers. For retained
/// WebP and PSD values, see create_missing_metadata(). Check ok() before
/// reading counts. A failed request leaves the caller's output unchanged.
MetadataNamedEditResult
edit_named_metadata(std::span<const std::byte> input,
                    MetadataNamedEditMode mode,
                    std::span<const MetadataAssignment> fields,
                    std::vector<std::byte>* output,
                    const MetadataNamedOptions& options = {}) noexcept;

const char*
metadata_named_edit_status_name(MetadataNamedEditStatus status) noexcept;

}  // namespace openmeta
OPENMETA_PUBLIC_END
