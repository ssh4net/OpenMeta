// SPDX-License-Identifier: Apache-2.0
// Kept separate from the read/display tables. Numeric values without a
// human-readable spelling still pass through the native schema validator.
constexpr MetadataNamedChoice kWhiteBalance[] = {
    { 0, "Auto" }, { 1, "Manual" }
};
constexpr MetadataNamedChoice kExposureMode[] = {
    { 0, "Auto" }, { 1, "Manual" }, { 2, "Auto bracket" }
};
constexpr MetadataNamedChoice kMetering[] = {
    { 0, "Unknown" }, { 1, "Average" }, { 2, "Center-weighted average" },
    { 3, "Spot" }, { 4, "Multi-spot" }, { 5, "Multi-segment" },
    { 6, "Partial" }, { 255, "Other" }
};
constexpr MetadataNamedChoice kProgram[] = {
    { 0, "Not Defined" }, { 1, "Manual" }, { 2, "Program AE" },
    { 3, "Aperture-priority AE" }, { 4, "Shutter speed priority AE" },
    { 5, "Creative (Slow speed)" }, { 6, "Action (High speed)" },
    { 7, "Portrait" }, { 8, "Landscape" }
};
constexpr MetadataNamedChoice kLight[] = {
    { 0, "Unknown" }, { 1, "Daylight" }, { 2, "Fluorescent" },
    { 3, "Tungsten (Incandescent)" }, { 4, "Flash" }, { 9, "Fine Weather" },
    { 10, "Cloudy" }, { 11, "Shade" }, { 12, "Daylight Fluorescent" },
    { 13, "Day White Fluorescent" }, { 14, "Cool White Fluorescent" },
    { 15, "White Fluorescent" }, { 16, "Warm White Fluorescent" },
    { 17, "Standard Light A" }, { 18, "Standard Light B" },
    { 19, "Standard Light C" }, { 20, "D55" }, { 21, "D65" }, { 22, "D75" },
    { 23, "D50" }, { 24, "ISO Studio Tungsten" }, { 255, "Other" }
};
constexpr MetadataNamedChoice kAltitudeRef[] = {
    { 0, "Above Sea Level" }, { 1, "Below Sea Level" }
};

constexpr MetadataNamedChoice kSensitivity[] = {
    { 0, "Unknown" }, { 1, "Standard Output Sensitivity" },
    { 2, "Recommended Exposure Index" }, { 3, "ISO Speed" },
    { 4, "Standard Output Sensitivity and Recommended Exposure Index" },
    { 5, "Standard Output Sensitivity and ISO Speed" },
    { 6, "Recommended Exposure Index and ISO Speed" },
    { 7, "Standard Output Sensitivity, Recommended Exposure Index and ISO Speed" }
};

constexpr MetadataNamedChoice kOrientation[] = {
    { 1, "Horizontal (normal)" }, { 2, "Mirror horizontal" }, { 3, "Rotate 180" },
    { 4, "Mirror vertical" }, { 5, "Mirror horizontal and rotate 270 CW" },
    { 6, "Rotate 90 CW" }, { 7, "Mirror horizontal and rotate 90 CW" },
    { 8, "Rotate 270 CW" }
};
constexpr MetadataNamedChoice kResolution[] = {
    { 1, "None" }, { 2, "Inches" }, { 3, "cm" }
};
constexpr MetadataNamedChoice kFocalResolution[] = {
    { 1, "None" }, { 2, "Inches" }, { 3, "cm" }, { 4, "mm" }, { 5, "um" }
};
constexpr MetadataNamedChoice kFlash[] = {
    { 0, "No Flash" }, { 1, "Fired" }, { 5, "Fired, Return not detected" },
    { 7, "Fired, Return detected" }, { 9, "On, Fired" }, { 16, "Off, Did not fire" },
    { 24, "Auto, Did not fire" }, { 25, "Auto, Fired" }, { 32, "No flash function" },
    { 65, "Fired, Red-eye reduction" }
};
constexpr MetadataNamedChoice kSensing[] = {
    { 1, "Not defined" }, { 2, "One-chip color area" }, { 3, "Two-chip color area" },
    { 4, "Three-chip color area" }, { 5, "Color sequential area" },
    { 7, "Trilinear" }, { 8, "Color sequential linear" }
};
constexpr MetadataNamedChoice kRendered[] = {
    { 0, "Normal" }, { 1, "Custom" }
};
constexpr MetadataNamedChoice kScene[] = {
    { 0, "Standard" }, { 1, "Landscape" }, { 2, "Portrait" }, { 3, "Night" }
};
constexpr MetadataNamedChoice kGain[] = {
    { 0, "None" }, { 1, "Low gain up" }, { 2, "High gain up" },
    { 3, "Low gain down" }, { 4, "High gain down" }
};
constexpr MetadataNamedChoice kContrast[] = {
    { 0, "Normal" }, { 1, "Low" }, { 2, "High" }
};
constexpr MetadataNamedChoice kSaturation[] = {
    { 0, "Normal" }, { 1, "Low" }, { 2, "High" }
};
constexpr MetadataNamedChoice kSharpness[] = {
    { 0, "Normal" }, { 1, "Soft" }, { 2, "Hard" }
};
constexpr MetadataNamedChoice kDistance[] = {
    { 0, "Unknown" }, { 1, "Macro" }, { 2, "Close" }, { 3, "Distant" }
};
constexpr MetadataNamedChoice kDifferential[] = {
    { 0, "No correction" }, { 1, "Differential corrected" }
};

constexpr Definition kSimpleDefinitions[] = {
#include "metadata_named_generated.inc"
    native_iptc("IPTC:DateCreated", 55U, 8U, Type::IptcDate),
    native_iptc("IPTC:TimeCreated", 60U, 11U, Type::IptcTime),
    native_iptc("IPTC:DigitalCreationDate", 62U, 8U, Type::IptcDate),
    native_iptc("IPTC:DigitalCreationTime", 63U, 11U, Type::IptcTime),
    native_iptc("IPTC:OriginatingProgram", 65U, 32U),
    native_iptc("IPTC:ProgramVersion", 70U, 10U),
    native_iptc("IPTC:Contact", 118U, 128U, Type::Text, true),
    exif("Composite:ISO", 0x8827, Type::Iso),
    xmp("XMP-xmp:CreatorTool", kXmp, "CreatorTool", Type::Text),
    xmp("XMP-xmp:CreateDate", kXmp, "CreateDate", Type::XmpDate),
    xmp("XMP-xmp:ModifyDate", kXmp, "ModifyDate", Type::XmpDate),
    xmp("XMP-xmp:MetadataDate", kXmp, "MetadataDate", Type::XmpDate),
    xmp("XMP-photoshop:DateCreated", detail::kIptcXmpNsPhotoshop, "DateCreated", Type::XmpDate),
    xmp("XMP-xmpRights:Marked", "http://ns.adobe.com/xap/1.0/rights/", "Marked", Type::Boolean),
    xmp("XMP-xmpRights:WebStatement", "http://ns.adobe.com/xap/1.0/rights/", "WebStatement", Type::Uri),
    xmp("XMP-xmpMM:DocumentID", kXmpMm, "DocumentID", Type::Uri),
    xmp("XMP-xmpMM:OriginalDocumentID", kXmpMm, "OriginalDocumentID", Type::Uri),
    xmp("XMP-xmpMM:InstanceID", kXmpMm, "InstanceID", Type::Uri),
    xmp("XMP-xmp:Rating", kXmp, "Rating", Type::Rating),
    xmp("XMP-xmp:Label", kXmp, "Label", Type::Text),
    xmp("XMP-xmpRights:UsageTerms", "http://ns.adobe.com/xap/1.0/rights/", "UsageTerms", Type::Lang),
    xmp("XMP-iptcExt:PersonInImage", detail::kNamedIptcExt, "PersonInImage", Type::Bag),
    xmp("XMP-iptcExt:AdditionalModelInformation", detail::kNamedIptcExt, "AddlModelInfo", Type::Text, 0U, "XMP-iptcExt:AddlModelInfo"),
    xmp("XMP-iptcExt:AIPromptInformation", detail::kNamedIptcExt, "AIPromptInformation", Type::Text),
    xmp("XMP-iptcExt:AIPromptWriterName", detail::kNamedIptcExt, "AIPromptWriterName", Type::Text),
    xmp("XMP-iptcExt:AISystemUsed", detail::kNamedIptcExt, "AISystemUsed", Type::Text),
    xmp("XMP-iptcExt:AISystemVersionUsed", detail::kNamedIptcExt, "AISystemVersionUsed", Type::Text),
    xmp("XMP-iptcExt:DigitalImageGUID", detail::kNamedIptcExt, "DigImageGUID", Type::Text, 0U, "XMP-iptcExt:DigImageGUID"),
    xmp("XMP-iptcExt:DigitalSourceType", detail::kNamedIptcExt, "DigitalSourceType", Type::Uri),
    xmp("XMP-iptcExt:Event", detail::kNamedIptcExt, "Event", Type::Lang),
    xmp("XMP-iptcExt:EventID", detail::kNamedIptcExt, "EventId", Type::Bag),
    xmp("XMP-iptcExt:MaxAvailHeight", detail::kNamedIptcExt, "MaxAvailHeight", Type::U32),
    xmp("XMP-iptcExt:MaxAvailWidth", detail::kNamedIptcExt, "MaxAvailWidth", Type::U32),
    xmp("XMP-iptcExt:ModelAge", detail::kNamedIptcExt, "ModelAge", Type::ModelAge),
    xmp("XMP-iptcExt:OrganisationInImageCode", detail::kNamedIptcExt, "OrganisationInImageCode", Type::Bag),
    xmp("XMP-iptcExt:OrganisationInImageName", detail::kNamedIptcExt, "OrganisationInImageName", Type::Bag),
    xmp("XMP-plus:CopyrightStatus", detail::kNamedPlus, "CopyrightStatus", Type::PlusTerm),
    xmp("XMP-plus:DataMining", detail::kNamedPlus, "DataMining", Type::PlusTerm),
    xmp("XMP-plus:ImageSupplierImageID", detail::kNamedPlus, "ImageSupplierImageID", Type::Text),
    xmp("XMP-plus:MinorModelAgeDisclosure", detail::kNamedPlus, "MinorModelAgeDisclosure", Type::PlusTerm),
    xmp("XMP-plus:ModelReleaseID", detail::kNamedPlus, "ModelReleaseID", Type::Bag),
    xmp("XMP-plus:ModelReleaseStatus", detail::kNamedPlus, "ModelReleaseStatus", Type::PlusTerm),
    xmp("XMP-plus:OtherConstraints", detail::kNamedPlus, "OtherConstraints", Type::Lang),
    xmp("XMP-plus:PropertyReleaseID", detail::kNamedPlus, "PropertyReleaseID", Type::Bag),
    xmp("XMP-plus:PropertyReleaseStatus", detail::kNamedPlus, "PropertyReleaseStatus", Type::PlusTerm),
    xmp("XMP-xmpRights:Owner", "http://ns.adobe.com/xap/1.0/rights/", "Owner", Type::Bag),
    xmp("XMP-iptcCore:AltTextAccessibility", detail::kIptcXmpNsIptcCore, "AltTextAccessibility", Type::Lang),
    xmp("XMP-iptcCore:ExtDescrAccessibility", detail::kIptcXmpNsIptcCore, "ExtDescrAccessibility", Type::Lang),
    xmp("XMP-iptcCore:IntellectualGenre", detail::kIptcXmpNsIptcCore, "IntellectualGenre", Type::Text),
    xmp("XMP-iptcCore:Scene", detail::kIptcXmpNsIptcCore, "Scene", Type::SceneCode),
    xmp("XMP-iptcCore:SubjectCode", detail::kIptcXmpNsIptcCore, "SubjectCode", Type::SubjectCode),
    contact("XMP-iptcCore:CreatorAddress", "XMP-iptcCore:CreatorContactInfo/CiAdrExtadr",
            "CreatorContactInfo/CiAdrExtadr"),
    contact("XMP-iptcCore:CreatorCity", "XMP-iptcCore:CreatorContactInfo/CiAdrCity",
            "CreatorContactInfo/CiAdrCity"),
    contact("XMP-iptcCore:CreatorRegion", "XMP-iptcCore:CreatorContactInfo/CiAdrRegion",
            "CreatorContactInfo/CiAdrRegion"),
    contact("XMP-iptcCore:CreatorPostalCode", "XMP-iptcCore:CreatorContactInfo/CiAdrPcode",
            "CreatorContactInfo/CiAdrPcode"),
    contact("XMP-iptcCore:CreatorCountry", "XMP-iptcCore:CreatorContactInfo/CiAdrCtry",
            "CreatorContactInfo/CiAdrCtry"),
    contact("XMP-iptcCore:CreatorWorkTelephone", "XMP-iptcCore:CreatorContactInfo/CiTelWork",
            "CreatorContactInfo/CiTelWork"),
    contact("XMP-iptcCore:CreatorWorkEmail", "XMP-iptcCore:CreatorContactInfo/CiEmailWork",
            "CreatorContactInfo/CiEmailWork"),
    contact("XMP-iptcCore:CreatorWorkURL", "XMP-iptcCore:CreatorContactInfo/CiUrlWork",
            "CreatorContactInfo/CiUrlWork"),
    { { "JPEG:Comment", "File:Comment", "text", true },
      Family::Jpeg, Type::Text, 0U, {}, {} },
    png("PNG:Title", "Title"),
    png("PNG:Author", "Author"),
    png("PNG:Description", "Description"),
    png("PNG:Copyright", "Copyright"),
    png("PNG:CreationTime", "Creation Time", "PNG:Creation Time"),
    png("PNG:Software", "Software"),
    png("PNG:Disclaimer", "Disclaimer"),
    png("PNG:Warning", "Warning", "PNG:PNGWarning"),
    png("PNG:Source", "Source"),
    png("PNG:Comment", "Comment"),
    png("PNG:Collection", "Collection"),
    png("PNG:Artist", "Artist"),
    png("PNG:CreateDate", "create-date", "PNG:create-date", Type::XmpDate),
    png("PNG:Document", "Document"),
    png("PNG:Label", "Label"),
    png("PNG:Make", "Make"),
    png("PNG:ModDate", "modify-date", "PNG:modify-date", Type::XmpDate),
    png("PNG:Model", "Model"),
    png("PNG:TimeStamp", "TimeStamp"),
    png("PNG:URL", "URL", {}, Type::Uri),
};
