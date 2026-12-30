// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/metadata_creation.h"

#include <array>
#include <cstddef>
#include <string_view>

namespace openmeta::detail {

inline constexpr size_t kMetadataLogicalFieldKindCount
    = static_cast<size_t>(MetadataCreationFieldKind::DigitalSourceType) + 1U;

struct MetadataLogicalFieldDescriptor final {
    std::string_view schema_ns;
    std::string_view property_path;
    MetadataCreationValueKind value_kind = MetadataCreationValueKind::Text;
    bool repeated                        = false;
    std::string_view companion_property_path;
    std::string_view alias_property_path;
    std::string_view alias_schema_ns;

    MetadataLogicalFieldDescriptor() = default;

    MetadataLogicalFieldDescriptor(std::string_view schema,
                                   std::string_view property,
                                   MetadataCreationValueKind value,
                                   bool is_repeated,
                                   std::string_view companion    = {},
                                   std::string_view alias        = {},
                                   std::string_view alias_schema = {}) noexcept
        : schema_ns(schema)
        , property_path(property)
        , value_kind(value)
        , repeated(is_repeated)
        , companion_property_path(companion)
        , alias_property_path(alias)
        , alias_schema_ns(alias_schema)
    {
    }
};

bool
metadata_logical_field_descriptor(MetadataCreationFieldKind kind,
                                  MetadataLogicalFieldDescriptor* out) noexcept;

bool
metadata_logical_text_is_valid(std::string_view text) noexcept;

bool
metadata_logical_gps_text_is_valid(MetadataCreationFieldKind kind,
                                   std::string_view value) noexcept;

/// Parse an XMP coordinate into exact native TIFF DMS components.
bool
metadata_gps_coordinate(std::string_view text, bool latitude,
                        std::array<URational, 3>* components,
                        char* reference) noexcept;

bool
metadata_gps_utc_time(std::string_view text,
                      std::array<URational, 3>* components) noexcept;

/// Parse the EXIF UTC clock alone, accepting an optional Z suffix.
bool
metadata_gps_utc_clock(std::string_view text,
                       std::array<URational, 3>* components) noexcept;

bool
metadata_logical_angle_is_valid(MetadataCreationFieldKind kind,
                                const MetadataCreationGpsAngle& angle) noexcept;

bool
metadata_logical_field_value_is_valid(
    const MetadataCreationField& field) noexcept;

bool
metadata_logical_value_kind_matches(
    const MetadataCreationField& field,
    const MetadataLogicalFieldDescriptor& descriptor) noexcept;

/// Materialize one validated logical field in the destination arena.
bool
metadata_logical_field_values(ByteArena& arena,
                              const MetadataCreationField& field,
                              MetaValue* primary,
                              MetaValue* companion) noexcept;

std::string_view
metadata_logical_indexed_property_path(std::string_view base, uint32_t index,
                                       std::array<char, 48U>* storage) noexcept;

}  // namespace openmeta::detail
