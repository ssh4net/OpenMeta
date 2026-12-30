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

constexpr Definition kDefinitions[] = {
    exif("IFD0:Artist", 0x013b, Type::Ascii),
    exif("IFD0:Make", 0x010f, Type::Ascii),
    exif("IFD0:Model", 0x0110, Type::Ascii),
    exif("IFD0:Software", 0x0131, Type::Ascii),
    exif("IFD0:Copyright", 0x8298, Type::Ascii),
    exif("IFD0:ImageDescription", 0x010e, Type::Ascii),
    exif("ExifIFD:LensMake", 0xa433, Type::Ascii),
    exif("ExifIFD:LensModel", 0xa434, Type::Ascii),
    exif("ExifIFD:BodySerialNumber", 0xa431, Type::Ascii, "ExifIFD:SerialNumber"),
    exif("ExifIFD:LensSerialNumber", 0xa435, Type::Ascii),
    exif("ExifIFD:WhiteBalance", 0xa403, Type::U16, {}, kWhiteBalance),
    exif("ExifIFD:MeteringMode", 0x9207, Type::U16, {}, kMetering),
    exif("ExifIFD:ExposureProgram", 0x8822, Type::U16, {}, kProgram),
    exif("ExifIFD:LightSource", 0x9208, Type::U16, {}, kLight),
    exif("ExifIFD:ExposureMode", 0xa402, Type::U16, {}, kExposureMode),
    exif("ExifIFD:ExposureTime", 0x829a, Type::PositiveRatio),
    exif("ExifIFD:FNumber", 0x829d, Type::PositiveRatio),
    exif("ExifIFD:ISOSpeedRatings", 0x8827, Type::PositiveShort, "ExifIFD:ISO"),
    exif("ExifIFD:FocalLength", 0x920a, Type::PositiveRatio),
    exif("ExifIFD:FocalLengthIn35mmFilm", 0xa405, Type::U16, "ExifIFD:FocalLengthIn35mmFormat"),
    exif("ExifIFD:ExposureBiasValue", 0x9204, Type::SRational, "ExifIFD:ExposureCompensation"),
    exif("ExifIFD:DateTimeOriginal", 0x9003, Type::Date, "Composite:SubSecDateTimeOriginal"),
    exif("ExifIFD:OffsetTimeOriginal", 0x9011, Type::Offset),
    exif("ExifIFD:SubSecTimeOriginal", 0x9291, Type::Subseconds),
    exif("IFD0:DateTime", 0x0132, Type::Date, "IFD0:ModifyDate"),
    exif("ExifIFD:DateTimeDigitized", 0x9004, Type::Date, "ExifIFD:CreateDate"),
    exif("ExifIFD:OffsetTime", 0x9010, Type::Offset),
    exif("ExifIFD:OffsetTimeDigitized", 0x9012, Type::Offset),
    exif("ExifIFD:SubSecTime", 0x9290, Type::Subseconds),
    exif("ExifIFD:SubSecTimeDigitized", 0x9292, Type::Subseconds),
    exif("Composite:ISO", 0x8827, Type::Iso),
    exif("ExifIFD:SensitivityType", 0x8830, Type::U16, {}, kSensitivity),
    exif("ExifIFD:StandardOutputSensitivity", 0x8831, Type::U32),
    exif("ExifIFD:RecommendedExposureIndex", 0x8832, Type::U32),
    exif("ExifIFD:ISOSpeed", 0x8833, Type::U32),
    exif("ExifIFD:ISOSpeedLatitudeyyy", 0x8834, Type::U32),
    exif("ExifIFD:ISOSpeedLatitudezzz", 0x8835, Type::U32),
    exif("GPS:GPSLatitude", 2, Type::Coordinate, "Composite:GPSLatitude"),
    exif("GPS:GPSLongitude", 4, Type::Coordinate, "Composite:GPSLongitude"),
    exif("GPS:GPSLatitudeRef", 1, Type::Reference),
    exif("GPS:GPSLongitudeRef", 3, Type::Reference),
    exif("GPS:GPSAltitude", 6, Type::Altitude, "Composite:GPSAltitude"),
    exif("GPS:GPSAltitudeRef", 5, Type::U8, {}, kAltitudeRef),
    iptc("IPTC:ObjectName", 5),
    iptc("IPTC:Headline", 105),
    iptc("IPTC:Caption-Abstract", 120),
    iptc("IPTC:By-line", 80),
    iptc("IPTC:Credit", 110),
    iptc("IPTC:Source", 115),
    iptc("IPTC:CopyrightNotice", 116),
    iptc("IPTC:Keywords", 25),
    iptc("IPTC:City", 90),
    iptc("IPTC:Province-State", 95),
    iptc("IPTC:Country-PrimaryLocationName", 101),
    iptc("IPTC:Country-PrimaryLocationCode", 100),
    mapped_xmp("XMP-dc:Title", 5),
    mapped_xmp("XMP-dc:Description", 120),
    mapped_xmp("XMP-dc:Rights", 116),
    mapped_xmp("XMP-dc:Creator", 80),
    mapped_xmp("XMP-dc:Subject", 25),
    mapped_xmp("XMP-photoshop:Credit", 110),
    mapped_xmp("XMP-photoshop:Headline", 105),
    mapped_xmp("XMP-photoshop:Source", 115),
    xmp("XMP-xmp:Rating", kXmp, "Rating", Type::Rating),
    xmp("XMP-xmp:Label", kXmp, "Label", Type::Text),
    xmp("XMP-xmpRights:UsageTerms", "http://ns.adobe.com/xap/1.0/rights/", "UsageTerms", Type::Lang),
    xmp("XMP-iptcExt:PersonInImage", "http://iptc.org/std/Iptc4xmpExt/2008-02-29/", "PersonInImage", Type::Bag),
};
