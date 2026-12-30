// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/api.h"
#include "openmeta/metadata_authoring.h"
#include "openmeta/metadata_creation.h"

#include <cstdint>
#include <span>
#include <string_view>

/**
 * \file metadata_named.h
 * \brief Transactional metadata creation from ordered names and values.
 */

OPENMETA_PUBLIC_BEGIN
namespace openmeta {

inline constexpr uint32_t kMetadataNamedContractVersion = 2U;
inline constexpr uint32_t kMetadataNamedMaxNameBytes    = 256U;

/// Borrowed for the duration of the call. Repeat a name for successive items.
struct MetadataAssignment final {
    std::string_view name;
    std::string_view value;
};

struct MetadataNamedChoice final {
    uint32_t value;
    std::string_view label;
};

/// Names and aliases include the group. An empty alias means no alternate name.
struct MetadataNamedTag final {
    std::string_view name;
    std::string_view alias;
    std::string_view type;
    bool repeatable = false;
    bool localized  = false;
    std::span<const MetadataNamedChoice> choices {};
};

/// Returns immutable, process-lifetime descriptors for supported assignments.
std::span<const MetadataNamedTag>
metadata_creation_tags() noexcept;

struct MetadataNamedOptions final {
    /// Also accept unqualified names in JPEG/TIFF preferred group order.
    bool preferred = false;
    /// These two budgets may only be tightened. Both names and values count.
    uint32_t max_fields     = kMetadataCreationMaxFields;
    uint64_t max_text_bytes = kMetadataCreationMaxTotalTextBytes;
    /// Reconcile shared descriptive, location and editorial fields and the
    /// digital creation timestamp. Fail on conflicts or precision loss.
    bool synchronize = false;
};

enum class MetadataNamedStatus : uint8_t {
    Ok,
    NullOutput,
    InvalidOptions,
    LimitExceeded,
    UnknownName,
    AmbiguousName,
    InvalidValue,
    OutOfRange,
    Duplicate,
    Conflict,
    ValidationFailed,
    Unsupported,
};

struct MetadataNamedResult final {
    MetadataNamedStatus status = MetadataNamedStatus::Ok;
    uint32_t failed_field      = kInvalidMetadataCreationFieldIndex;
    uint32_t entries_created   = 0U;
    MetadataValidationIssueCode validation_issue
        = MetadataValidationIssueCode::None;

    bool ok() const noexcept { return status == MetadataNamedStatus::Ok; }
};

/// Construct a finalized store. On failure the original output is unchanged.
/// Use a trailing '#' for numeric enum input and '-fr' or '-x-default' on
/// localized properties. The reported failing assignment is indexed from zero.
MetadataNamedResult
create_named_metadata(std::span<const MetadataAssignment> fields,
                      MetaStore* output,
                      const MetadataNamedOptions& options = {}) noexcept;

const char*
metadata_named_status_name(MetadataNamedStatus status) noexcept;

}  // namespace openmeta
OPENMETA_PUBLIC_END
