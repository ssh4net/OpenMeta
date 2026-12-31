// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/metadata_named.h"

#include <cstdint>
#include <vector>

namespace openmeta::detail {

struct NamedSubject final {
    uint32_t field  = kInvalidMetadataCreationFieldIndex;
    uint32_t right  = 0U;
    uint32_t bottom = 0U;
};

// Version and attribution may already exist in an image. Keep input indexes
// so a target-dependent failure can still identify the original assignment.
struct NamedExifRequirements final {
    uint32_t version              = 0U;
    uint32_t version_field        = kInvalidMetadataCreationFieldIndex;
    uint32_t unicode_comment      = kInvalidMetadataCreationFieldIndex;
    uint32_t version3             = kInvalidMetadataCreationFieldIndex;
    bool version3_for_legacy_text = false;
    uint32_t development          = kInvalidMetadataCreationFieldIndex;
    uint32_t composite            = kInvalidMetadataCreationFieldIndex;
    uint32_t artist               = kInvalidMetadataCreationFieldIndex;
    uint32_t software             = kInvalidMetadataCreationFieldIndex;
    bool supplies_artist          = false;
    bool supplies_software        = false;
    NamedSubject area;
    NamedSubject location;
};

// A request may inherit an existing EXIF version or companion. A final
// detached request has neither an existing store nor a pending image read.
MetadataNamedResult
check_named_exif_request(const NamedExifRequirements& requirements,
                         bool pending_image) noexcept;

MetadataNamedResult
finish_named_exif_request(const NamedExifRequirements& requirements,
                          const MetaStore& target,
                          std::span<const MetadataAssignment> fields,
                          MetaStore* request) noexcept;

MetadataNamedStatus
named_exif_words(uint16_t tag, std::string_view text,
                 std::vector<std::byte>* bytes, MetaValueView* value,
                 NamedSubject* geometry) noexcept;

}  // namespace openmeta::detail
