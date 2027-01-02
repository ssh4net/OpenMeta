// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/api.h"
#include "openmeta/metadata_authoring.h"
#include "openmeta/metadata_creation.h"
#include "openmeta/xmp_dump.h"

#include <cstdint>
#include <span>
#include <string_view>

/**
 * \file metadata_named.h
 * \brief Transactional metadata creation from ordered names and values.
 */

OPENMETA_PUBLIC_BEGIN
namespace openmeta {

inline constexpr uint32_t kMetadataNamedContractVersion = 3U;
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

/// Returns immutable, process-lifetime descriptors for built-in assignments.
/// Replace each [] with a canonical positive index, starting at one.
std::span<const MetadataNamedTag>
metadata_creation_tags() noexcept;

/// Per-request custom XMP schema. The qualified name starts with XMP-prefix:.
/// Use [] for each array of records, for example XMP-lab:Jobs[]/Title.
/// None denotes text. Bag and Seq take repeated values or indexed records.
/// LangAlt takes a language suffix. Parent structures can be implicit.
/// Array parents must be declared. Indices are dense from one per parent.
/// The supported record-item qualifier is ?rdf:type.
struct MetadataNamedXmpField final {
    std::string_view name;
    XmpContainerKind kind = XmpContainerKind::None;
};

/// Parse a custom field type (text, struct, bag, seq or lang_alt).
bool
metadata_named_xmp_kind(std::string_view type, XmpContainerKind* kind) noexcept;

struct MetadataNamedOptions final {
    /// Accept unqualified names in EXIF, IIM, XMP order where available.
    /// A destination without IIM can use a mapped XMP property.
    /// Unqualified DateCreated keeps its Photoshop XMP meaning. Use the
    /// IPTC group for native date and time assignments.
    bool preferred = false;
    /// These budgets may only be tightened. Text includes names and values,
    /// namespace URIs, prefixes and custom field names. The field count limits
    /// assignments. At most 1,024 custom field declarations may be supplied.
    uint32_t max_fields     = kMetadataCreationMaxFields;
    uint64_t max_text_bytes = kMetadataCreationMaxTotalTextBytes;
    /// Reconcile shared descriptive, location and editorial fields and
    /// the separate content and digital creation timestamps. Reject
    /// conflicts and precision loss. IIM times require a full matching date.
    bool synchronize = false;
    /// Borrowed until return. Explicit URI/prefix pairs and custom field
    /// shapes are local to this request. Unused declarations write nothing.
    std::span<const XmpNamespacePrefix> xmp_namespaces {};
    std::span<const MetadataNamedXmpField> xmp_fields {};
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
/// localized properties. JPEG:Comment and PNG fields require a group prefix.
/// A bare PNG keyword has no language tag. A suffix adds a language entry
/// just before the text entry. The reported failure index starts from zero.
/// Supply the four digits of ExifIFD:ExifVersion for versioned text and
/// development fields. Subject coordinates describe the encoded image before
/// orientation. Structured measurements use /Columns, /Rows and repeated
/// /Values. A detached request cannot check the actual image dimensions.
MetadataNamedResult
create_named_metadata(std::span<const MetadataAssignment> fields,
                      MetaStore* output,
                      const MetadataNamedOptions& options = {}) noexcept;

const char*
metadata_named_status_name(MetadataNamedStatus status) noexcept;

}  // namespace openmeta
OPENMETA_PUBLIC_END
