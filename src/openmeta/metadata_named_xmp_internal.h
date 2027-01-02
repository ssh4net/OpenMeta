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
    { "XMP-iptcExt:LocationCreated[]/exif:GPSLatitude", {}, "degrees" },
    { "XMP-iptcExt:LocationCreated[]/exif:GPSLongitude", {}, "degrees" },
    { "XMP-iptcExt:LocationCreated[]/exif:GPSAltitude", {}, "metres" },
    { "XMP-iptcExt:LocationCreated[]/exif:GPSAltitudeRef", {}, "reference" },
    { "XMP-iptcExt:LocationCreated[]/xmp:Identifier", {}, "uri", true },
    { "XMP-iptcExt:LocationShown[]/Sublocation", {}, "text" },
    { "XMP-iptcExt:LocationShown[]/City", {}, "text" },
    { "XMP-iptcExt:LocationShown[]/ProvinceState", {}, "text" },
    { "XMP-iptcExt:LocationShown[]/CountryName", {}, "text" },
    { "XMP-iptcExt:LocationShown[]/CountryCode", {}, "country_code" },
    { "XMP-iptcExt:LocationShown[]/WorldRegion", {}, "text" },
    { "XMP-iptcExt:LocationShown[]/LocationName", {}, "lang_alt", false, true },
    { "XMP-iptcExt:LocationShown[]/LocationId", {}, "uri", true },
    { "XMP-iptcExt:LocationShown[]/exif:GPSLatitude", {}, "degrees" },
    { "XMP-iptcExt:LocationShown[]/exif:GPSLongitude", {}, "degrees" },
    { "XMP-iptcExt:LocationShown[]/exif:GPSAltitude", {}, "metres" },
    { "XMP-iptcExt:LocationShown[]/exif:GPSAltitudeRef", {}, "reference" },
    { "XMP-iptcExt:LocationShown[]/xmp:Identifier", {}, "uri", true },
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
    { "XMP-iptcExt:ArtworkOrObject[]/AOCircaDateCreated", {}, "text" },
    { "XMP-iptcExt:ArtworkOrObject[]/AOCopyrightNotice", {}, "text" },
    { "XMP-iptcExt:ArtworkOrObject[]/AOCurrentCopyrightOwnerName", {}, "text" },
    { "XMP-iptcExt:ArtworkOrObject[]/AOCurrentLicensorName", {}, "text" },
    { "XMP-iptcExt:ArtworkOrObject[]/AOSource", {}, "text" },
    { "XMP-iptcExt:ArtworkOrObject[]/AOSourceInvNo", {}, "text" },
    { "XMP-iptcExt:ArtworkOrObject[]/AOTitle", {}, "lang_alt", false, true },
    { "XMP-iptcExt:ArtworkOrObject[]/AOContentDescription",
      {},
      "lang_alt",
      false,
      true },
    { "XMP-iptcExt:ArtworkOrObject[]/AOContributionDescription",
      {},
      "lang_alt",
      false,
      true },
    { "XMP-iptcExt:ArtworkOrObject[]/AOPhysicalDescription",
      {},
      "lang_alt",
      false,
      true },
    { "XMP-iptcExt:ArtworkOrObject[]/AOCreator", {}, "seq", true },
    { "XMP-iptcExt:ArtworkOrObject[]/AOCreatorId", {}, "seq", true },
    { "XMP-iptcExt:ArtworkOrObject[]/AOCurrentCopyrightOwnerId", {}, "uri" },
    { "XMP-iptcExt:ArtworkOrObject[]/AOCurrentLicensorId", {}, "uri" },
    { "XMP-iptcExt:ArtworkOrObject[]/AOSourceInvURL", {}, "uri" },
    { "XMP-iptcExt:ArtworkOrObject[]/AODateCreated", {}, "xmp_date" },
    { "XMP-iptcExt:ArtworkOrObject[]/AOStylePeriod", {}, "text", true },
    { "XMP-iptcExt:PersonInImageWDetails[]/PersonName",
      {},
      "lang_alt",
      false,
      true },
    { "XMP-iptcExt:PersonInImageWDetails[]/PersonDescription",
      {},
      "lang_alt",
      false,
      true },
    { "XMP-iptcExt:PersonInImageWDetails[]/PersonId", {}, "uri", true },
    { "XMP-iptcExt:PersonInImageWDetails[]/PersonCharacteristic[]/CvTermId",
      {},
      "uri" },
    { "XMP-iptcExt:PersonInImageWDetails[]/PersonCharacteristic[]/CvId",
      {},
      "uri" },
    { "XMP-iptcExt:PersonInImageWDetails[]/PersonCharacteristic[]/CvTermName",
      {},
      "lang_alt",
      false,
      true },
    { "XMP-iptcExt:PersonInImageWDetails[]/PersonCharacteristic[]/CvTermRefinedAbout",
      {},
      "uri" },
    { "XMP-iptcExt:ProductInImage[]/ProductName", {}, "lang_alt", false, true },
    { "XMP-iptcExt:ProductInImage[]/ProductDescription",
      {},
      "lang_alt",
      false,
      true },
    { "XMP-iptcExt:ProductInImage[]/ProductId", {}, "uri", true },
    { "XMP-iptcExt:ProductInImage[]/ProductGTIN", {}, "text" },
    { "XMP-iptcExt:AboutCvTerm[]/CvTermId", {}, "uri" },
    { "XMP-iptcExt:AboutCvTerm[]/CvId", {}, "uri" },
    { "XMP-iptcExt:AboutCvTerm[]/CvTermName", {}, "lang_alt", false, true },
    { "XMP-iptcExt:AboutCvTerm[]/CvTermRefinedAbout", {}, "uri" },
    { "XMP-iptcExt:Genre[]/CvTermId", {}, "uri" },
    { "XMP-iptcExt:Genre[]/CvId", {}, "uri" },
    { "XMP-iptcExt:Genre[]/CvTermName", {}, "lang_alt", false, true },
    { "XMP-iptcExt:Genre[]/CvTermRefinedAbout", {}, "uri" },
    { "XMP-iptcExt:Contributor[]/xmp:Identifier", {}, "uri", true },
    { "XMP-iptcExt:Contributor[]/Name", {}, "lang_alt", false, true },
    { "XMP-iptcExt:Contributor[]/Role", {}, "text", true },
    { "XMP-iptcExt:EmbdEncRightsExpr[]/EncRightsExpr", {}, "text" },
    { "XMP-iptcExt:EmbdEncRightsExpr[]/RightsExprEncType", {}, "text" },
    { "XMP-iptcExt:EmbdEncRightsExpr[]/RightsExprLangId", {}, "uri" },
    { "XMP-iptcExt:LinkedEncRightsExpr[]/LinkedRightsExpr", {}, "uri" },
    { "XMP-iptcExt:LinkedEncRightsExpr[]/RightsExprEncType", {}, "text" },
    { "XMP-iptcExt:LinkedEncRightsExpr[]/RightsExprLangId", {}, "uri" },
    { "XMP-iptcExt:RegistryId[]/RegOrgId", {}, "text" },
    { "XMP-iptcExt:RegistryId[]/RegItemId", {}, "text" },
    { "XMP-iptcExt:RegistryId[]/RegEntryRole", {}, "uri" },
    { "XMP-plus:CopyrightOwner[]/CopyrightOwnerName", {}, "text" },
    { "XMP-plus:CopyrightOwner[]/CopyrightOwnerID", {}, "text" },
    { "XMP-plus:ImageCreator[]/ImageCreatorName", {}, "text" },
    { "XMP-plus:ImageCreator[]/ImageCreatorID", {}, "text" },
    { "XMP-plus:ImageSupplier[]/ImageSupplierName", {}, "text" },
    { "XMP-plus:ImageSupplier[]/ImageSupplierID", {}, "text" },
    { "XMP-plus:Licensor[]/LicensorName", {}, "text" },
    { "XMP-plus:Licensor[]/LicensorID", {}, "text" },
    { "XMP-plus:Licensor[]/LicensorEmail", {}, "text" },
    { "XMP-plus:Licensor[]/LicensorURL", {}, "uri" },
    { "XMP-plus:Licensor[]/LicensorStreetAddress", {}, "text" },
    { "XMP-plus:Licensor[]/LicensorExtendedAddress", {}, "text" },
    { "XMP-plus:Licensor[]/LicensorCity", {}, "text" },
    { "XMP-plus:Licensor[]/LicensorRegion", {}, "text" },
    { "XMP-plus:Licensor[]/LicensorPostalCode", {}, "text" },
    { "XMP-plus:Licensor[]/LicensorCountry", {}, "text" },
    { "XMP-plus:Licensor[]/LicensorTelephone1", {}, "text" },
    { "XMP-plus:Licensor[]/LicensorTelephoneType1", {}, "uri" },
    { "XMP-plus:Licensor[]/LicensorTelephone2", {}, "text" },
    { "XMP-plus:Licensor[]/LicensorTelephoneType2", {}, "uri" },
};

/// Container and value types that cannot both fit in MetadataNamedTag::type.
/// The public descriptor says "seq" while this table preserves each leaf's
/// scalar type for value validation.
struct NamedXmpShape final {
    std::string_view name;
    XmpContainerKind kind;
    std::string_view value_type;
};

inline constexpr NamedXmpShape kNamedXmpShapes[] = {
    { "XMP-iptcExt:ArtworkOrObject[]/AOCreator", XmpContainerKind::Seq, "text" },
    { "XMP-iptcExt:ArtworkOrObject[]/AOCreatorId", XmpContainerKind::Seq,
      "uri" },
};

/// Every concrete structured record must carry these members. Indexed
/// members require at least one value; scalar members require the exact leaf.
struct NamedRequiredRecordMember final {
    std::string_view uri;
    std::string_view record;
    std::string_view member;
};

inline constexpr NamedRequiredRecordMember kNamedRequiredRecordMembers[] = {
    { kNamedIptcExt, "AboutCvTerm", "CvTermId" },
    { kNamedIptcExt, "Genre", "CvTermId" },
    { kNamedIptcExt, "PersonCharacteristic", "CvTermId" },
    { kNamedIptcExt, "Contributor", "xmp:Identifier" },
    { kNamedIptcExt, "EmbdEncRightsExpr", "EncRightsExpr" },
    { kNamedIptcExt, "LinkedEncRightsExpr", "LinkedRightsExpr" },
    { kNamedIptcExt, "RegistryId", "RegOrgId" },
    { kNamedIptcExt, "RegistryId", "RegItemId" },
};

struct NamedPairedRecordMember final {
    std::string_view uri;
    std::string_view record;
    std::string_view first;
    std::string_view second;
};

/// These pairs are optional as a whole. If either member is assigned, its
/// partner must be assigned in the same concrete record.
inline constexpr NamedPairedRecordMember kNamedPairedRecordMembers[] = {
    { kNamedIptcExt, "LocationCreated", "exif:GPSLatitude",
      "exif:GPSLongitude" },
    { kNamedIptcExt, "LocationCreated", "exif:GPSAltitude",
      "exif:GPSAltitudeRef" },
    { kNamedIptcExt, "LocationShown", "exif:GPSLatitude", "exif:GPSLongitude" },
    { kNamedIptcExt, "LocationShown", "exif:GPSAltitude",
      "exif:GPSAltitudeRef" },
    { kNamedPlus, "Licensor", "LicensorTelephone1", "LicensorTelephoneType1" },
    { kNamedPlus, "Licensor", "LicensorTelephone2", "LicensorTelephoneType2" },
};

struct NamedRecordLimit final {
    std::string_view uri;
    std::string_view record;
    uint32_t maximum;
};

inline constexpr NamedRecordLimit kNamedRecordLimits[] = {
    { kNamedPlus, "CopyrightOwner", 3U },
    { kNamedPlus, "ImageCreator", 3U },
    { kNamedPlus, "ImageSupplier", 1U },
    { kNamedPlus, "Licensor", 3U },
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
/// copies the complete mixed-family request. Keep paths and normalized values stable after binding.
struct NamedXmpPlan final {
    std::vector<std::string> paths;
    std::vector<std::string> normalized_values;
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

struct NamedExifRequirements;

/// The image route retains the requested dimensions and EXIF context so it
/// can check both against the encoded target before publishing any edits.
MetadataNamedResult
build_named_store(std::span<const MetadataAssignment> fields, MetaStore* output,
                  const MetadataNamedOptions& options,
                  NamedRegionBounds* bounds, bool native_iptc = true,
                  NamedExifRequirements* requirements = nullptr) noexcept;

}  // namespace openmeta::detail
