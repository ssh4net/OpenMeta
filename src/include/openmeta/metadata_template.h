// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/metadata_named.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

/**
 * \file metadata_template.h
 * \brief Bounded parsing of flat JSON and CSV metadata assignments.
 */

OPENMETA_PUBLIC_BEGIN
namespace openmeta {

inline constexpr std::size_t kMetadataTemplateMaxInputBytes = 16U * 1024U
                                                              * 1024U;
inline constexpr uint32_t kMetadataTemplateContractVersion = 1U;
inline constexpr uint32_t kMetadataTemplateMaxFields
    = kMetadataCreationMaxFields;
inline constexpr std::size_t kMetadataTemplateMaxTotalTextBytes
    = kMetadataCreationMaxTotalTextBytes;
inline constexpr std::size_t kMetadataTemplateMaxValueBytes
    = kMetadataCreationMaxTextBytesPerField;

enum class MetadataTemplateFormat : uint8_t { Json, Csv };

enum class MetadataTemplateStatus : uint8_t {
    Ok,
    NullOutput,
    InvalidFormat,
    InvalidSyntax,
    InvalidUtf8,
    InvalidShape,
    DuplicateKey,
    SelectionNotFound,
    AmbiguousSelection,
    LimitExceeded,
    AllocationFailed,
};

struct MetadataTemplateResult final {
    MetadataTemplateStatus status = MetadataTemplateStatus::Ok;
    std::size_t offset            = 0U;
    uint32_t failed_field         = kInvalidMetadataCreationFieldIndex;

    bool ok() const noexcept { return status == MetadataTemplateStatus::Ok; }
};

/// Owns decoded assignment text. Assignment views remain valid across moves.
class MetadataTemplate final {
public:
    MetadataTemplate() noexcept                          = default;
    MetadataTemplate(const MetadataTemplate&)            = delete;
    MetadataTemplate& operator=(const MetadataTemplate&) = delete;
    MetadataTemplate(MetadataTemplate&& other) noexcept;
    MetadataTemplate& operator=(MetadataTemplate&& other) noexcept;

    std::span<const MetadataAssignment> assignments() const& noexcept;
    std::span<const MetadataAssignment> assignments() const&& = delete;

private:
    std::unique_ptr<char[]> text_ {};
    std::unique_ptr<MetadataAssignment[]> assignments_ {};
    std::size_t assignment_count_ = 0U;

    friend MetadataTemplateResult parse_metadata_template(
        std::string_view source, MetadataTemplateFormat format,
        MetadataTemplate* output, std::string_view source_file) noexcept;
};

const char*
metadata_template_status_name(MetadataTemplateStatus status) noexcept;

/// Parse one bounded flat JSON or CSV request transactionally. On failure,
/// offset is a zero-based byte position in the original input; failed_field is
/// zero-based when an assignment caused the failure, otherwise it is
/// kInvalidMetadataCreationFieldIndex. JSON arrays and name,value CSV rows
/// preserve empty values. In wide CSV, empty cells are sparse and omitted.
MetadataTemplateResult
parse_metadata_template(std::string_view source, MetadataTemplateFormat format,
                        MetadataTemplate* output,
                        std::string_view source_file = {}) noexcept;

}  // namespace openmeta
OPENMETA_PUBLIC_END
