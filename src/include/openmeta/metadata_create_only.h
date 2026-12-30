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
 * \file metadata_create_only.h
 * \brief Add named metadata that is absent from an existing JPEG or TIFF.
 */

OPENMETA_PUBLIC_BEGIN
namespace openmeta {

inline constexpr uint32_t kMetadataCreateOnlyContractVersion = 3U;

enum class MetadataCreateOnlyStatus : uint8_t {
    Ok,
    NullOutput,
    UnsupportedFormat,
    NamedCreationFailed,
    InputReadFailed,
    UnsafeCarrier,
    IncompatibleMetadata,
    PreparationFailed,
    EditFailed,
    VerificationFailed,
};

/**
 * Transaction result for create-only JPEG/TIFF byte editing.
 *
 * Counts refer to native metadata entries, including generated companion
 * entries. `created` counts entries added to the target. `preserved` counts
 * existing entries matching a requested key or compound group. `rejected`
 * counts missing candidate or companion entries withheld by an occupied
 * compound group; exact existing-key matches are reported as preserved.
 */
struct MetadataCreateOnlyResult final {
    MetadataCreateOnlyStatus status = MetadataCreateOnlyStatus::Ok;
    uint32_t created                = 0U;
    uint32_t preserved              = 0U;
    uint32_t rejected               = 0U;
    uint32_t failed_field           = kInvalidMetadataCreationFieldIndex;
    MetadataNamedResult named;
    TransferStatus transfer_status = TransferStatus::Ok;

    bool ok() const noexcept { return status == MetadataCreateOnlyStatus::Ok; }
};

/**
 * Add absent named metadata to an existing JPEG or classic TIFF byte stream.
 *
 * The request is authored and validated before the input is classified. The
 * output is replaced only after the edited bytes pass readback verification.
 * Unsupported containers, unsafe carriers, or preservation failures leave the
 * caller's output unchanged. With synchronize enabled, selected existing
 * native groups must match the complete request. A conflicting value or an
 * incomplete existing list/group returns IncompatibleMetadata. An occupied
 * XMP record or list protects the complete root from partial insertions.
 * New IPTC pixel coordinates and MWG applied dimensions are checked against
 * the JPEG frame or primary TIFF directory before display orientation.
 * When a JPEG edit adds only XMP, the typed editor validates the XMP store
 * and OpenMeta compares all bytes outside the XMP segments. Only the planned
 * size and offset changes in an MPF index are allowed. A decoded EXIF value
 * that cannot be authored may remain untouched. Source read errors still
 * fail the request.
 */
MetadataCreateOnlyResult
create_missing_metadata(std::span<const std::byte> input,
                        std::span<const MetadataAssignment> fields,
                        std::vector<std::byte>* output,
                        const MetadataNamedOptions& options = {}) noexcept;

const char*
metadata_create_only_status_name(MetadataCreateOnlyStatus status) noexcept;

}  // namespace openmeta
OPENMETA_PUBLIC_END
