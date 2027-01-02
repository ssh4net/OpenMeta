# SPDX-License-Identifier: Apache-2.0
"""Independent wire expectations for every advertised named creation field."""

from fractions import Fraction
import struct
import xml.etree.ElementTree as ET

from cli_metacreate_structures import check_structured_catalog
from creation_iptc_ext import check_extension_catalog
from creation_photographic import check_photographic_catalog
from creation_capture import capture_fields, capture_values, plain_tiff
from creation_native_text import itxt, jpeg_comment


# (name, tag, TIFF type, input[, decoded value]). Counts are checked by
# comparing tuples, complete text and binary prefixes including their lengths.
IFD0 = [
    ("Artist", 0x13B, 2, "J. Example"), ("Copyright", 0x8298, 2, "Studio"),
    ("ImageDescription", 0x10E, 2, "Description"), ("Make", 0x10F, 2, "Camera"),
    ("Model", 0x110, 2, "Prototype"), ("Orientation", 0x112, 3, "Rotate 90 CW", 6),
    ("XResolution", 0x11A, 5, "300"), ("YResolution", 0x11B, 5, "150"),
    ("ResolutionUnit", 0x128, 3, "Inches", 2), ("Software", 0x131, 2, "Example"),
    ("DateTime", 0x132, 2, "2026:12:31 00:00:00"),
]

EXIF = [
    ("ExposureTime", 0x829A, 5, "1/125"), ("FNumber", 0x829D, 5, "2.8"),
    ("ExposureProgram", 0x8822, 3, "Manual", 1),
    ("SpectralSensitivity", 0x8824, 2, "Visible"),
    ("ISOSpeedRatings", 0x8827, 3, "250"), ("SensitivityType", 0x8830, 3, "7"),
    ("StandardOutputSensitivity", 0x8831, 4, "250"),
    ("RecommendedExposureIndex", 0x8832, 4, "250"),
    ("ISOSpeed", 0x8833, 4, "250"),
    ("ISOSpeedLatitudeyyy", 0x8834, 4, "125"),
    ("ISOSpeedLatitudezzz", 0x8835, 4, "500"),
    ("DateTimeOriginal", 0x9003, 2, "2026:12:24 12:15:05"),
    ("DateTimeDigitized", 0x9004, 2, "2026:12:25 09:13:06"),
    ("OffsetTime", 0x9010, 2, "+00:00"), ("OffsetTimeOriginal", 0x9011, 2, "+05:30"),
    ("OffsetTimeDigitized", 0x9012, 2, "-04:00"),
    ("ShutterSpeedValue", 0x9201, 10, "-1/2"), ("ApertureValue", 0x9202, 5, "3"),
    ("BrightnessValue", 0x9203, 10, "-5/7"), ("ExposureBiasValue", 0x9204, 10, "-1/3"),
    ("MaxApertureValue", 0x9205, 5, "5/2"), ("SubjectDistance", 0x9206, 5, "2.1"),
    ("MeteringMode", 0x9207, 3, "Spot", 3), ("LightSource", 0x9208, 3, "Daylight", 1),
    ("Flash", 0x9209, 3, "Auto, Fired", 25), ("FocalLength", 0x920A, 5, "50"),
    ("UserComment", 0x9286, 7, "Hello"), ("SubSecTime", 0x9290, 2, "03"),
    ("SubSecTimeOriginal", 0x9291, 2, "00450"), ("SubSecTimeDigitized", 0x9292, 2, "0001"),
    ("Temperature", 0x9400, 10, "-5/2"), ("Humidity", 0x9401, 5, "60"),
    ("Pressure", 0x9402, 5, "1013"), ("WaterDepth", 0x9403, 10, "5/4"),
    ("Acceleration", 0x9404, 5, "9.81"), ("CameraElevationAngle", 0x9405, 10, "-2"),
    ("FlashEnergy", 0xA20B, 5, "13/2"), ("FocalPlaneXResolution", 0xA20E, 5, "4172"),
    ("FocalPlaneYResolution", 0xA20F, 5, "4173"),
    ("FocalPlaneResolutionUnit", 0xA210, 3, "mm", 4),
    ("ExposureIndex", 0xA215, 5, "160"), ("SensingMethod", 0xA217, 3, "Trilinear", 7),
    ("CustomRendered", 0xA401, 3, "Custom", 1), ("ExposureMode", 0xA402, 3, "Manual", 1),
    ("WhiteBalance", 0xA403, 3, "Auto", 0), ("DigitalZoomRatio", 0xA404, 5, "1.5"),
    ("FocalLengthIn35mmFilm", 0xA405, 3, "75"), ("SceneCaptureType", 0xA406, 3, "Night", 3),
    ("GainControl", 0xA407, 3, "Low gain up", 1), ("Contrast", 0xA408, 3, "High", 2),
    ("Saturation", 0xA409, 3, "Low", 1), ("Sharpness", 0xA40A, 3, "Soft", 1),
    ("SubjectDistanceRange", 0xA40C, 3, "Distant", 3),
    ("ImageUniqueID", 0xA420, 2, "ABCDEF0123456789abcdef0123456789"),
    ("CameraOwnerName", 0xA430, 2, "Photographer"),
    ("BodySerialNumber", 0xA431, 2, "01A"), ("LensSpecification", 0xA432, 5, "24 70 2.8 2.8"),
    ("LensMake", 0xA433, 2, "Brand"), ("LensModel", 0xA434, 2, "24-70"),
    ("LensSerialNumber", 0xA435, 2, "Lens01"),
]

GPS = [
    ("GPSLatitudeRef", 1, 2, "S"), ("GPSLatitude", 2, 5, "-33.75", (33, 45, 0)),
    ("GPSLongitudeRef", 3, 2, "E"), ("GPSLongitude", 4, 5, "151.5", (151, 30, 0)),
    ("GPSAltitudeRef", 5, 1, "Below Sea Level", 1), ("GPSAltitude", 6, 5, "-8.5", Fraction(17, 2)),
    ("GPSTimeStamp", 7, 5, "13:07:28.125", (13, 7, Fraction(225, 8))),
    ("GPSSatellites", 8, 2, "7"), ("GPSStatus", 9, 2, "A"), ("GPSMeasureMode", 10, 2, "3"),
    ("GPSDOP", 11, 5, "1.5"), ("GPSSpeedRef", 12, 2, "K"), ("GPSSpeed", 13, 5, "2.5"),
    ("GPSTrackRef", 14, 2, "T"), ("GPSTrack", 15, 5, "75"),
    ("GPSImgDirectionRef", 16, 2, "M"), ("GPSImgDirection", 17, 5, "150"),
    ("GPSMapDatum", 18, 2, "WGS-84"),
    ("GPSDestLatitudeRef", 19, 2, "N"), ("GPSDestLatitude", 20, 5, "82.125", (82, 7, 30)),
    ("GPSDestLongitudeRef", 21, 2, "W"), ("GPSDestLongitude", 22, 5, "-110.5", (110, 30, 0)),
    ("GPSDestBearingRef", 23, 2, "T"), ("GPSDestBearing", 24, 5, "359.99"),
    ("GPSDestDistanceRef", 25, 2, "N"), ("GPSDestDistance", 26, 5, "25.75"),
    ("GPSProcessingMethod", 27, 7, "GPS"), ("GPSAreaInformation", 28, 7, "Harbor"),
    ("GPSDateStamp", 29, 2, "2024:02:29"), ("GPSDifferential", 30, 3, "Differential corrected", 1),
    ("GPSHPositioningError", 31, 5, "1/4"),
]

# IIM, XMP and a value that fits each of the two native representations.
SHARED = [
    (5, "ObjectName", "dc:title", "Photo"), (10, "Urgency", "photoshop:Urgency", "5"),
    (15, "Category", "photoshop:Category", "ART"),
    (20, "SupplementalCategories", "photoshop:SupplementalCategories", "Culture"),
    (25, "Keywords", "dc:subject", "lake"),
    (40, "SpecialInstructions", "photoshop:Instructions", "No cropping"),
    (80, "By-line", "dc:creator", "A. Lee"),
    (85, "By-lineTitle", "photoshop:AuthorsPosition", "Photographer"),
    (90, "City", "photoshop:City", "Rome"),
    (92, "Sub-location", "iptcCore:Location", "Garden"),
    (95, "Province-State", "photoshop:State", "Lazio"),
    (100, "Country-PrimaryLocationCode", "iptcCore:CountryCode", "ITA"),
    (101, "Country-PrimaryLocationName", "photoshop:Country", "Italy"),
    (103, "OriginalTransmissionReference", "photoshop:TransmissionReference", "A01"),
    (105, "Headline", "photoshop:Headline", "First light"),
    (110, "Credit", "photoshop:Credit", "Archive"),
    (115, "Source", "photoshop:Source", "Studio"),
    (116, "CopyrightNotice", "dc:rights", "All rights reserved"),
    (120, "Caption-Abstract", "dc:description", "Sunrise"),
    (122, "Writer-Editor", "photoshop:CaptionWriter", "Editor"),
]

XMP = {
    "xmp:CreatorTool": "Creator", "xmp:CreateDate": "2025-01-02T01:23:45Z",
    "xmp:ModifyDate": "2025-01-03T12:34:56+09:00",
    "xmp:MetadataDate": "2025-01-04T12:34:56.012Z",
    "photoshop:DateCreated": "2025-01-01T00:00:00Z",
    "xmpRights:WebStatement": "https://example.org/terms", "xmpRights:Marked": "True",
    "xmpMM:DocumentID": "urn:example:document", "xmpMM:OriginalDocumentID": "urn:example:original",
    "xmpMM:InstanceID": "urn:example:instance", "xmp:Rating": "4", "xmp:Label": "Blue",
    "xmpRights:UsageTerms": "Editorial use", "iptcExt:PersonInImage": "Model",
    "iptcCore:AltTextAccessibility": "Two boats at sunrise",
    "iptcCore:ExtDescrAccessibility": "Two fishing boats near the south pier.",
    "iptcCore:IntellectualGenre": "Reportage",
    "iptcCore:Scene": "010100", "iptcCore:SubjectCode": "01002003",
}

NS = {
    "dc": "http://purl.org/dc/elements/1.1/",
    "photoshop": "http://ns.adobe.com/photoshop/1.0/",
    "iptcCore": "http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/",
    "iptcExt": "http://iptc.org/std/Iptc4xmpExt/2008-02-29/",
    "xmp": "http://ns.adobe.com/xap/1.0/",
    "xmpRights": "http://ns.adobe.com/xap/1.0/rights/",
    "xmpMM": "http://ns.adobe.com/xap/1.0/mm/",
    "rdf": "http://www.w3.org/1999/02/22-rdf-syntax-ns#",
}


def parse_exif(data):
    assert data[:4] in (b"II*\0", b"MM\0*")
    order = "<" if data[:2] == b"II" else ">"

    def uint(pos):
        return struct.unpack_from(order + "I", data, pos)[0]

    def read_directory(pos):
        result = {}
        count, = struct.unpack_from(order + "H", data, pos)
        for i in range(count):
            entry = pos + 2 + 12 * i
            tag, kind, items = struct.unpack_from(order + "HHI", data, entry)
            size = items * {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 7: 1, 10: 8, 129: 1}[kind]
            at = uint(entry + 8) if size > 4 else entry + 8
            block = data[at:at + size]
            assert tag not in result and len(block) == size
            if kind in (2, 129):
                assert block.endswith(b"\0")
                value = block[:-1].decode("ascii" if kind == 2 else "utf-8")
            elif kind == 3 and items > 1:
                value = struct.unpack(order + str(items) + "H", block)
            elif kind == 7 or (kind == 1 and items > 1):
                value = block
            elif kind in (5, 10):
                value = tuple(Fraction(a, b) for a, b in struct.iter_unpack(
                    order + ("II" if kind == 5 else "ii"), block))
                if items == 1:
                    value, = value
            else:
                value, = struct.unpack(order + {1: "B", 3: "H", 4: "I"}[kind], block)
            result[tag] = (kind, value)
        return result

    root = read_directory(uint(4))
    groups = {"IFD0": root}
    for key, tag in (("ExifIFD", 0x8769), ("GPS", 0x8825)):
        if tag in root:
            groups[key] = read_directory(root.pop(tag)[1])
    return groups


def native_value(kind, text, expected):
    if expected:
        return expected[0]
    if kind == 2:
        return text
    if kind == 7:
        return b"ASCII\0\0\0" + text.encode()
    if kind in (5, 10):
        numbers = tuple(map(Fraction, text.split()))
        return numbers if len(numbers) > 1 else numbers[0]
    return int(text)


def check_catalog(run, work):
    table = run("--list").decode().splitlines()[1:]
    aliases = {line.split("\t")[0]: line.split("\t")[1] for line in table}
    names = set()

    def write(fmt, name, pairs):
        args = [key + "=" + value for key, value in pairs]
        names.update(key for key, _ in pairs)
        run("--format", fmt, "--output", name, *args)
        return (work / name).read_bytes()

    groups = {"IFD0": IFD0, "ExifIFD": EXIF, "GPS": GPS}
    fields = [(group + ":" + row[0], row[3]) for group, rows in groups.items() for row in rows]
    payload = write("exif", "all.exif", fields)
    parsed = parse_exif(payload)
    assert parsed["GPS"].pop(0) == (1, b"\2\3\0\0")
    for group, rows in groups.items():
        for name, tag, kind, text, *expected in rows:
            wanted = (kind, native_value(kind, text, expected))
            assert parsed[group].pop(tag) == wanted, (group, name, wanted)
        assert not parsed[group], parsed[group]
    # An alias must select the same group and native key as the primary name.
    alternate = [(aliases[key] or key, value) for key, value in fields]
    assert write("exif", "alias.exif", alternate) == payload
    iso = parse_exif(write("exif", "iso.exif", [("Composite:ISO", "102400")]))
    assert iso["ExifIFD"] == {0x8827: (3, 65535), 0x8830: (3, 3), 0x8833: (4, 102400)}

    native_iptc = [("IPTC:" + name, value) for _, name, _, value in SHARED]
    iptc = write("iptc", "all.iim", native_iptc)
    actual = {}
    pos = 0
    while pos < len(iptc):
        prefix, record, dataset, size = struct.unpack_from(">BBBH", iptc, pos)
        assert (prefix, record) == (28, 2) and dataset not in actual
        pos += 5
        actual[dataset] = iptc[pos:pos + size].decode("ascii")
        pos += size
    assert actual == {dataset: value for dataset, _, _, value in SHARED}

    properties = {path: value for _, _, path, value in SHARED}
    properties.update(XMP)
    native_xmp = [("XMP-" + path, value) for path, value in properties.items()]
    xmp = write("xmp", "all.xmp", native_xmp)
    packet = ET.fromstring(xmp)
    for path, value in properties.items():
        node = packet.find(".//" + path, NS)
        assert node is not None, path
        if path in ("iptcCore:AltTextAccessibility", "iptcCore:ExtDescrAccessibility",
                    "iptcCore:Scene", "iptcCore:SubjectCode"):
            assert len(node) == 1, path
        if list(node):
            container, = node
            shape = {"dc:creator": "Seq", "dc:subject": "Bag", "iptcExt:PersonInImage": "Bag",
                     "iptcCore:Scene": "Bag", "iptcCore:SubjectCode": "Bag",
                     "photoshop:SupplementalCategories": "Bag"}.get(path, "Alt")
            assert container.tag == "{" + NS["rdf"] + "}" + shape, path
            node, = container
            if shape == "Alt":
                assert node.get("{http://www.w3.org/XML/1998/namespace}lang") == "x-default"
        assert node.text == value, (path, node.text, value)
    names.update(check_structured_catalog(run, work))
    names.update(check_extension_catalog(run, work))
    names.update(check_photographic_catalog(run, work))
    captures = capture_fields()
    native = write("exif", "capture.exif", captures)
    assert parse_exif(native) == capture_values("<" if native[:2] == b"II" else ">")
    alternate = [(aliases[key] or key, value) for key, value in captures]
    assert write("exif", "capture-alias.exif", alternate) == native
    # Verify big-endian payloads directly rather than normalizing both through
    # the library. Rational words swap, but each UTF-16 setting keeps its BOM.
    original = plain_tiff(">")
    (work / "big.tiff").write_bytes(original)
    args = [k + "=" + v for k, v in captures]
    run("--input", "big.tiff", "--output", "big-edited.tiff", *args)
    updated = (work / "big-edited.tiff").read_bytes()
    assert updated.startswith(b"MM\0*")
    actual = parse_exif(updated)
    assert actual["ExifIFD"] == capture_values(">")["ExifIFD"]
    at = actual["IFD0"][273][1]
    assert updated[at:at + 31 * 23] == original[-31 * 23:]
    run("--input", "big-edited.tiff", "--output", "big-again.tiff", *args)
    assert (work / "big-again.tiff").read_bytes() == updated
    fields_png = [
        ("Title", "Garden"), ("Author", "A. Lee"), ("Description", "First snow"),
        ("Copyright", "A. Lee 2026"), ("Creation Time", "2026-12-31T02:30:00Z"),
        ("Software", "Export"), ("Disclaimer", "Draft"), ("Warning", "Proof only"),
        ("Source", "Film"), ("Comment", "Scan"), ("Collection", "Winter"),
        ("Artist", "Painter"), ("create-date", "2026-12-29T10:11:12Z"),
        ("Document", "Master"), ("Label", "Select"), ("Make", "Example"),
        ("modify-date", "2026-12-30T13:14:15Z"), ("Model", "Example 9"),
        ("TimeStamp", "2026-12-31T02:00:00Z"), ("URL", "https://example.org/"),
    ]
    canonical = {"Creation Time": "CreationTime", "create-date": "CreateDate",
                 "modify-date": "ModDate"}
    png = [("PNG:" + canonical.get(keyword, keyword), text) for keyword, text in fields_png]
    expected = b"".join(itxt(keyword, text) for keyword, text in fields_png)
    assert write("png-text", "all.itxt", png) == expected
    alternate = [(aliases[tag] or tag, text) for tag, text in png]
    assert write("png-text", "alias.itxt", alternate) == expected
    for tag in ("JPEG:Comment", "File:Comment"):
        assert write("jpeg-com", tag[:4] + ".com", [(tag, "My comment")]) == jpeg_comment("My comment")
    assert len(aliases) == len(table)
    assert {key.lower() for key in names} == {
        key.lower() for pair in aliases.items() for key in pair if key
    }, (set(aliases) - names, names - set(aliases))
    # Composite:ISO and explicit sensitivity fields are mutually exclusive.
    return fields + native_iptc + native_xmp
