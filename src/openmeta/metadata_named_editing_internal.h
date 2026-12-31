// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/metadata_editing.h"
#include "openmeta/metadata_named_editing.h"

#include "metadata_named_exif_internal.h"
#include "metadata_named_xmp_internal.h"
#include "metadata_png_creation_internal.h"

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace openmeta::detail {

// One native selector per participating family. Names and URIs refer to
// the immutable catalog or the request, never to a temporary parser buffer.
struct NamedEditTarget final {
    MetaKeyKind kind;
    std::string_view group;
    uint16_t id;
    std::string_view path {};
    std::string_view language {};
    bool list   = false;
    bool record = false;
};

struct NamedEditField final {
    uint32_t index;
    std::vector<NamedEditTarget> targets;
};

struct NamedEditPlan final {
    std::vector<NamedEditField> fields;
    std::vector<NamedPngTextEdit> png;
    uint32_t comment = kInvalidMetadataCreationFieldIndex;
    NamedRegionBounds bounds;
    NamedExifRequirements exif;
    MetaStore requested;
    // Operations borrow active keys from the input and values from requested.
    std::vector<MetadataTypedEditingOperation> operations;
    bool has_exif = false;
    bool has_iptc = false;
    bool has_xmp  = false;
};

MetadataNamedResult
describe_named_edits(MetadataNamedEditMode mode,
                     std::span<const MetadataAssignment> fields,
                     const MetadataNamedOptions& options, bool native_iptc,
                     NamedEditPlan* plan) noexcept;

MetadataNamedEditResult
prepare_named_edits(MetadataNamedEditMode mode,
                    std::span<const MetadataAssignment> fields,
                    const MetadataNamedOptions& options, bool native_iptc,
                    NamedEditPlan* plan) noexcept;

MetadataNamedEditResult
plan_named_edits(const MetaStore& input, MetadataNamedEditMode mode,
                 std::span<const MetadataAssignment> fields,
                 const MetadataNamedOptions& options, bool native_iptc,
                 NamedEditPlan* plan) noexcept;

uint32_t
named_exif_group(std::string_view ifd, uint16_t tag) noexcept;

MetaKeyView
named_key_view(const MetaKey& key, const ByteArena& arena) noexcept;

bool
named_authoring_view(const Entry& entry, const ByteArena& arena,
                     MetadataAuthoringEntry* out) noexcept;

bool
named_value_equal(const MetaStore& left_store, const Entry& left,
                  const MetaStore& right_store, const Entry& right) noexcept;

bool
named_iptc_utf8(const MetaStore& store) noexcept;

bool
named_value_has_non_ascii(const Entry& entry, const ByteArena& arena) noexcept;

}  // namespace openmeta::detail
