// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/metadata_named.h"

#include <array>
#include <string>
#include <vector>

namespace openmeta::detail {

inline constexpr std::string_view kNamedIptcExt
    = "http://iptc.org/std/Iptc4xmpExt/2008-02-29/";
inline constexpr std::string_view kNamedMwg
    = "http://www.metadataworkinggroup.com/schemas/regions/";
inline constexpr std::string_view kNamedArea
    = "http://ns.adobe.com/xmp/sType/Area#";
inline constexpr std::string_view kNamedPlus
    = "http://ns.useplus.org/ldf/xmp/1.0/";

/// [] is a one-based record index in a concrete assignment. A list-valued
/// leaf instead takes successive assignments to the same record and field.
inline constexpr MetadataNamedTag kNamedStructuredTags[] = {
    { "XMP-iptcExt:LocationCreated[]/Sublocation", {}, "text" },
    { "XMP-iptcExt:LocationCreated[]/City", {}, "text" },
    { "XMP-iptcExt:LocationCreated[]/ProvinceState", {}, "text" },
    { "XMP-iptcExt:LocationCreated[]/CountryName", {}, "text" },
    { "XMP-iptcExt:LocationCreated[]/CountryCode", {}, "country_code" },
    { "XMP-iptcExt:LocationCreated[]/WorldRegion", {}, "text" },
    { "XMP-iptcExt:LocationCreated[]/LocationName", {}, "lang_alt", false, true },
    { "XMP-iptcExt:LocationCreated[]/LocationId", {}, "uri", true },
    { "XMP-iptcExt:LocationShown[]/Sublocation", {}, "text" },
    { "XMP-iptcExt:LocationShown[]/City", {}, "text" },
    { "XMP-iptcExt:LocationShown[]/ProvinceState", {}, "text" },
    { "XMP-iptcExt:LocationShown[]/CountryName", {}, "text" },
    { "XMP-iptcExt:LocationShown[]/CountryCode", {}, "country_code" },
    { "XMP-iptcExt:LocationShown[]/WorldRegion", {}, "text" },
    { "XMP-iptcExt:LocationShown[]/LocationName", {}, "lang_alt", false, true },
    { "XMP-iptcExt:LocationShown[]/LocationId", {}, "uri", true },
    { "XMP-plus:Licensee[]/LicenseeName", {}, "text" },
    { "XMP-plus:Licensee[]/LicenseeID", {}, "text" },
    { "XMP-iptcExt:ImageRegion[]/rId", {}, "text" },
    { "XMP-iptcExt:ImageRegion[]/Name", {}, "lang_alt", false, true },
    { "XMP-iptcExt:ImageRegion[]/rCtype[]/Name", {}, "lang_alt", false, true },
    { "XMP-iptcExt:ImageRegion[]/rCtype[]/xmp:Identifier", {}, "uri", true },
    { "XMP-iptcExt:ImageRegion[]/rRole[]/Name", {}, "lang_alt", false, true },
    { "XMP-iptcExt:ImageRegion[]/rRole[]/xmp:Identifier", {}, "uri", true },
    { "XMP-iptcExt:ImageRegion[]/RegionBoundary/rbShape", {}, "region_shape" },
    { "XMP-iptcExt:ImageRegion[]/RegionBoundary/rbUnit", {}, "region_unit" },
    { "XMP-iptcExt:ImageRegion[]/RegionBoundary/rbX", {}, "real" },
    { "XMP-iptcExt:ImageRegion[]/RegionBoundary/rbY", {}, "real" },
    { "XMP-iptcExt:ImageRegion[]/RegionBoundary/rbW", {}, "positive_real" },
    { "XMP-iptcExt:ImageRegion[]/RegionBoundary/rbH", {}, "positive_real" },
    { "XMP-iptcExt:ImageRegion[]/RegionBoundary/rbRx", {}, "positive_real" },
    { "XMP-iptcExt:ImageRegion[]/RegionBoundary/rbVertices[]/rbX", {}, "real" },
    { "XMP-iptcExt:ImageRegion[]/RegionBoundary/rbVertices[]/rbY", {}, "real" },
    { "XMP-mwg-rs:Regions/AppliedToDimensions/stDim:w", {}, "pixel_dimension" },
    { "XMP-mwg-rs:Regions/AppliedToDimensions/stDim:h", {}, "pixel_dimension" },
    { "XMP-mwg-rs:Regions/AppliedToDimensions/stDim:unit", {}, "pixel_unit" },
    { "XMP-mwg-rs:Regions/RegionList[]/Name", {}, "text" },
    { "XMP-mwg-rs:Regions/RegionList[]/Type", {}, "text" },
    { "XMP-mwg-rs:Regions/RegionList[]/Description", {}, "text" },
    { "XMP-mwg-rs:Regions/RegionList[]/Area/stArea:x", {}, "real" },
    { "XMP-mwg-rs:Regions/RegionList[]/Area/stArea:y", {}, "real" },
    { "XMP-mwg-rs:Regions/RegionList[]/Area/stArea:w", {}, "positive_real" },
    { "XMP-mwg-rs:Regions/RegionList[]/Area/stArea:h", {}, "positive_real" },
    { "XMP-mwg-rs:Regions/RegionList[]/Area/stArea:unit",
      {},
      "normalized_unit" },
};

inline bool
named_absolute_uri(std::string_view text) noexcept
{
    const auto colon = text.find(':');
    if (colon == text.npos || !colon || colon + 1U == text.size())
        return false;
    for (size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c <= 0x20U || c >= 0x7fU)
            return false;
        if (i < colon && !(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z')
            && !(i > 0U
                 && ((c >= '0' && c <= '9') || c == '-' || c == '.'
                     || c == '+')))
            return false;
    }
    return true;
}

struct NamedRegionDimension final {
    uint32_t pixels = 0U;
    uint32_t field  = kInvalidMetadataCreationFieldIndex;
};

struct NamedRegionBounds final {
    NamedRegionDimension minimum_width;
    NamedRegionDimension minimum_height;
    NamedRegionDimension applied_width;
    NamedRegionDimension applied_height;
};

struct NamedXmpEntry final {
    uint32_t field;
    MetadataAuthoringEntry entry;
};

/// Paths own the storage borrowed by entries until create_metadata_store
/// copies the complete mixed-family request. Never resize paths after binding.
struct NamedXmpPlan final {
    std::vector<std::string> paths;
    std::vector<NamedXmpEntry> entries;
    NamedRegionBounds bounds;
};

MetadataNamedStatus
validate_named_xmp_options(const MetadataNamedOptions& options,
                           uint64_t* remaining) noexcept;

MetadataNamedResult
plan_named_xmp(std::span<const MetadataAssignment> fields,
               std::span<const uint32_t> selected,
               const MetadataNamedOptions& options,
               NamedXmpPlan* plan) noexcept;

/// Check complete region geometry only for fields selected by the named API.
MetadataNamedResult
validate_named_regions(std::span<const MetadataAssignment> fields,
                       std::span<const uint32_t> selected,
                       NamedRegionBounds* bounds) noexcept;

/// The image creation route retains the dimensions collected while parsing
/// fields so it can check them against the actual target before editing.
MetadataNamedResult
build_named_store(std::span<const MetadataAssignment> fields, MetaStore* output,
                  const MetadataNamedOptions& options,
                  NamedRegionBounds* bounds, bool native_iptc = true) noexcept;

}  // namespace openmeta::detail
