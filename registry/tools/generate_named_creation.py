#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate the reviewed named-authoring subset of the native write schemas.

Run this script with --check in a source checkout. A new read name or a
schema change cannot silently grant a new write route. No build-time Python
interpreter or third-party registry is required.
"""
import argparse
import json
from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[2]
NATIVE = ROOT / "src/openmeta"
OUT = NATIVE / "metadata_named_generated.inc"
GROUPS = {"Ifd0": "IFD0", "ImageIfd": "IFD0", "ExifIfd": "ExifIFD", "GpsIfd": "GPS"}
REGISTRY = {"IFD0": "ifd", "ExifIFD": "exififd", "GPS": "gpsifd"}

# These are reviewed authoring permissions. Pixel layout, offsets, version
# claims, encoded profiles and context-dependent image structures stay out.
ACCEPT = {
    "IFD0": {
        0x010E, 0x010F, 0x0110, 0x0112, 0x011A, 0x011B, 0x0128, 0x0131,
        0x0132, 0x013B, 0x8298,
    },
    "ExifIFD": {
        0x829A, 0x829D, 0x8822, 0x8824, 0x8827, *range(0x8830, 0x8836),
        0x9000, 0x9003, 0x9004, 0x9010, 0x9011, 0x9012, *range(0x9201, 0x920B),
        0x9214, 0x9286, 0x9287, 0x9290, 0x9291, 0x9292, *range(0x9400, 0x9406),
        0xA000, 0xA20B, 0xA20E, 0xA20F, 0xA210, 0xA214, 0xA215, 0xA217,
        *range(0xA401, 0xA40B), *range(0xA40C, 0xA413), 0xA420, *range(0xA430, 0xA43D),
    },
    "GPS": set(range(1, 32)),  # GPSVersionID is a generated companion.
}
ALIASES = {
    "DateTime": "IFD0:ModifyDate",
    "BodySerialNumber": "ExifIFD:SerialNumber",
    "Temperature": "ExifIFD:AmbientTemperature",
    "CameraOwnerName": "ExifIFD:OwnerName",
    "ISOSpeedRatings": "ExifIFD:ISO",
    "FocalLengthIn35mmFilm": "ExifIFD:FocalLengthIn35mmFormat",
    "ExposureBiasValue": "ExifIFD:ExposureCompensation",
    "DateTimeOriginal": "Composite:SubSecDateTimeOriginal",
    "DateTimeDigitized": "ExifIFD:CreateDate",
    "LensSpecification": "ExifIFD:LensInfo",
    "GPSLatitude": "Composite:GPSLatitude",
    "GPSLongitude": "Composite:GPSLongitude",
    "GPSAltitude": "Composite:GPSAltitude",
}
CHOICES = {
    "Orientation": "Orientation", "ResolutionUnit": "Resolution",
    "FocalPlaneResolutionUnit": "FocalResolution", "WhiteBalance": "WhiteBalance",
    "MeteringMode": "Metering", "ExposureProgram": "Program", "LightSource": "Light",
    "ExposureMode": "ExposureMode", "SensitivityType": "Sensitivity",
    "GPSAltitudeRef": "AltitudeRef", "GPSDifferential": "Differential",
    "Flash": "Flash", "SensingMethod": "Sensing", "CustomRendered": "Rendered",
    "SceneCaptureType": "Scene", "GainControl": "Gain", "Contrast": "Contrast",
    "Saturation": "Saturation", "Sharpness": "Sharpness", "SubjectDistanceRange": "Distance",
}
IIM = {
    5: "ObjectName", 10: "Urgency", 15: "Category", 20: "SupplementalCategories",
    25: "Keywords", 40: "SpecialInstructions", 80: "By-line", 85: "By-lineTitle",
    90: "City", 92: "Sub-location", 95: "Province-State", 100: "Country-PrimaryLocationCode",
    101: "Country-PrimaryLocationName", 103: "OriginalTransmissionReference",
    105: "Headline", 110: "Credit", 115: "Source", 116: "CopyrightNotice",
    120: "Caption-Abstract", 122: "Writer-Editor",
}


def input_type(group, name, wire, low, high):
    """Return the input conversion for a reviewed count and TIFF type."""
    if wire == "kUndefined" and (low, high) == (4, 4) and name in {"ExifVersion", "FlashpixVersion"}:
        return "Version"
    if wire == "kUndefined" and (low, high) == (6, 0) and name == "LearningOptOutIn":
        return "Learning"
    if wire == "kShort" and (name, low, high) in {("SubjectArea", 2, 4), ("SubjectLocation", 2, 2)}:
        return "SubjectArea" if name == "SubjectArea" else "SubjectPoint"
    if wire == "kUtf8" and (low, high) == (1, 0) and name == "DevelopmentTypeDescription":
        return "Utf8"
    if wire == "kShort" and (low, high) == (1, 1) and name == "DevelopmentType":
        return "Development"
    if wire == "kAscii | kUtf8" and (low, high) == (1, 0):
        return "ExifText"
    if "kAscii" in wire:
        if name in {"DateTime", "DateTimeOriginal", "DateTimeDigitized"} and (low, high) == (20, 20):
            return "Date"
        if name.startswith("OffsetTime") and (low, high) == (7, 7):
            return "Offset"
        if name == "GPSDateStamp" and (low, high) == (11, 11):
            return "GpsDate"
        if name == "ImageUniqueID" and (low, high) == (33, 33):
            return "Ascii"
        if group == "GPS" and (low, high) == (2, 2):
            return "Reference"
        if (low, high) == (1, 0):
            return "Subseconds" if name.startswith("SubSecTime") else "Ascii"
    if wire == "kUndefined" and name in {"UserComment", "GPSProcessingMethod", "GPSAreaInformation"}:
        if high == 0 and low <= 8:
            return "UserComment" if name == "UserComment" else "Prefixed"
    if wire == "kShort" and name == "ISOSpeedRatings" and (low, high) == (1, 0):
        return "PositiveShort"
    if wire == "kRational":
        if name == "LensSpecification" and (low, high) == (4, 4):
            return "Lens"
        if group == "GPS" and (low, high) == (3, 3):
            return "GpsTime" if name == "GPSTimeStamp" else "Coordinate"
        if (low, high) == (1, 1):
            if name == "GPSAltitude":
                return "Altitude"
            if name in {"ExposureTime", "FNumber", "FocalLength", "XResolution", "YResolution",
                        "FocalPlaneXResolution", "FocalPlaneYResolution", "ExposureIndex"}:
                return "PositiveRatio"
            return "URational"
    if wire in {"kByte", "kShort", "kLong", "kSRational"} and (low, high) == (1, 1):
        return {"kByte": "U8", "kShort": "U16", "kLong": "U32", "kSRational": "SRational"}[wire]
    raise ValueError(f"Review {group}:{name} ({wire}, {low}..{high})")


def native_definitions():
    body = (NATIVE / "metadata_store_validate.cc").read_text(encoding="utf-8")
    body = body.split("TagSchema kTagSchemas[] = {", 1)[1].split("};", 1)[0]
    rows = re.findall(r"\{\s*SchemaIfd::(\w+),\s*0x([0-9A-Fa-f]+)U,\s*([^,]+),"
                      r"\s*(\d+)U,\s*(\d+)U,\s*true\s*\}", body)
    schemas = {}
    for key, tag, wire, low, high in rows:
        if key not in GROUPS:
            continue
        field = GROUPS[key], int(tag, 16)
        if field in schemas:
            raise ValueError(f"Duplicate schema {field}")
        schemas[field] = (" ".join(wire.split()), int(low), int(high))
    for group, ids in ACCEPT.items():
        records = (ROOT / "registry/exif/standard" / (REGISTRY[group] + ".jsonl"))
        names = {}
        for line in records.read_text(encoding="utf-8").splitlines():
            row = json.loads(line)
            if row["kind"] != "exif.tag" or row["ifd"] != REGISTRY[group]:
                raise ValueError(f"Unexpected EXIF record {row}")
            tag = int(row["tag"], 16)
            if tag not in ids:
                continue
            if tag in names:
                raise ValueError(f"Duplicate registry ID {group} {tag:#x}")
            names[tag] = row["name"]
        for tag in sorted(ids):
            name = names[tag]
            kind = input_type(group, name, *schemas[group, tag])
            tail = ""
            if name in CHOICES or name in ALIASES:
                tail = ", " + (json.dumps(ALIASES[name]) if name in ALIASES else "{}")
            if name in CHOICES:
                tail += ", k" + CHOICES[name]
            yield f'    exif("{group}:{name}", 0x{tag:04x}, Type::{kind}{tail}),'


def descriptive_definitions():
    source = (NATIVE / "metadata_translation_iptc_xmp_mapping_internal.h").read_text(encoding="utf-8")
    mappings = re.findall(r'MetadataDescriptiveTranslationMapping::\w+,\s*\w+,\s*"(\w+)",'
                          r'\s*"(\w+)",\s*"[^"]*",\s*(\d+)U,', source)
    if len(mappings) != len(IIM) or {int(tag) for _, _, tag in mappings} != set(IIM):
        raise ValueError("Review the IPTC/XMP mapping table")
    for tag, name in sorted(IIM.items()):
        yield f'    iptc("IPTC:{name}", {tag}),'
    for prefix, prop, tag in mappings:
        if prefix == "Iptc4xmpCore":
            prefix = "iptcCore"
        name = prop[:1].upper() + prop[1:]
        yield f'    mapped_xmp("XMP-{prefix}:{name}", {tag}),'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    lines = [
        "// SPDX-License-Identifier: Apache-2.0",
        "// Generated by registry/tools/generate_named_creation.py. Do not edit.",
        *native_definitions(), *descriptive_definitions(),
    ]
    data = "\n".join(lines) + "\n"
    if args.check:
        if not OUT.is_file() or OUT.read_text(encoding="utf-8") != data:
            sys.exit(f"Regenerate {OUT.relative_to(ROOT)}")
    else:
        OUT.write_bytes(data.encode("utf-8"))


if __name__ == "__main__":
    main()
