# SPDX-License-Identifier: Apache-2.0
"""Independent TIFF wire expectations for the named EXIF capture fields."""

import struct


TEXT = {
    "ImageTitle": "朝", "Photographer": "J. Lee", "ImageEditor": "Renée",
    "CameraFirmware": "1.25", "RAWDevelopingSoftware": "Studio",
    "ImageEditingSoftware": "Édition", "MetadataEditingSoftware": "Test",
}

SUMMARY = {
    "TotalExposurePeriod": (7, 12),
    "SumOfExposureTimesOfAll": (7, 12),
    "SumOfExposureTimesOfUsed": (0, 0),
    "MaxExposureTimesOfAll": (1, 3),
    "MaxExposureTimesOfUsed": (0, 0),
    "MinExposureTimesOfAll": (1, 4),
    "MinExposureTimesOfUsed": (0, 0),
}
EXPOSURES = [(1, 3), (1, 4)]
OECF = [(-3, 2), (124, 10), (1, 2), (0, 1)]
SFR = [(1, 10), (1, 1), (3, 2), (4, 1)]
SETTINGS = ["A & <", "日😀"]


def capture_fields():
    items = [
        ("SubjectArea", "9 5 8 4"), ("SubjectLocation", "3 7"),
        ("FlashpixVersion", "0100"), ("LearningOptOutIn", "0 1 2 2"),
        ("DevelopmentType", "2 4"), ("DevelopmentTypeDescription", "Custom"),
        ("DistortionCorrection", "1"), ("ChromaticAberrationCorrection", "0"),
        ("ShadingCorrection", "1"), ("NoiseReduction", "3"),
        *TEXT.items(), ("UserComment", "Tōkyō"),
        ("CompositeImageCount", "2 2"),
        ("CompositeImage", "Composite Image Captured While Shooting"),
    ]
    prefix = "CompositeImageExposureTimes/"
    items.extend((prefix + k, f"{a}/{b}") for k, (a, b) in SUMMARY.items())
    items.append((prefix + "NumberOfSequences", "1"))
    items.append((prefix + "NumberOfImagesInSequences", "2"))
    items.extend((prefix + "Values", f"{a}/{b}") for a, b in EXPOSURES)
    for key, names, values in (("OECF/", ("Y", "Cr"), OECF),
                               ("SpatialFrequencyResponse/", ("N", "S"), SFR)):
        items.extend(((key + "Columns", "2"), (key + "Rows", "2")))
        items.extend((key + "Names", v) for v in names)
        items.extend((key + "Values", f"{a}/{b}") for a, b in values)
    items += [("DeviceSettingDescription/Columns", "2"),
              ("DeviceSettingDescription/Rows", "2")]
    items.extend(("DeviceSettingDescription/Values", v) for v in SETTINGS)
    # Supply the version and required companions last to check order independence.
    items.append(("ExifVersion", "0310"))
    return [("ExifIFD:" + key, v) for key, v in items] + [
        ("IFD0:Artist", "Méo"), ("IFD0:Software", "Camera"),
    ]


def capture_values(order):
    def pack(fmt, *values):
        return struct.pack(order + fmt, *values)

    def rationals(values, fmt="II"):
        return b"".join(pack(fmt, *v) for v in values)

    dims = pack("HH", 2, 2)
    settings = b"".join(b"\xff\xfe" + s.encode("utf-16-le") + b"\0\0" for s in SETTINGS)
    exif = {
        0x8828: (7, dims + b"Y\0Cr\0" + rationals(OECF, "ii")),
        0x9000: (7, b"0310"), 0x9214: (3, (9, 5, 8, 4)),
        0x9286: (7, b"UNICODE\0" + "Tōkyō".encode()),
        0x9287: (7, pack("5H", 2, 0, 1, 2, 2)), 0xA000: (7, b"0100"),
        0xA20C: (7, dims + b"N\0S\0" + rationals(SFR)),
        0xA214: (3, (3, 7)), 0xA40B: (7, dims + settings),
        0xA40D: (3, 0x0204), 0xA40E: (129, "Custom"),
        0xA40F: (3, 1), 0xA410: (3, 0), 0xA411: (3, 1), 0xA412: (3, 3),
        0xA460: (3, 3), 0xA461: (3, (2, 2)),
        0xA462: (7, rationals(SUMMARY.values()) + pack("HH", 1, 2) + rationals(EXPOSURES)),
    }
    for tag, text in enumerate(TEXT.values(), 0xA436):
        exif[tag] = (2 if text.isascii() else 129, text)
    return {"IFD0": {0x13B: (129, "Méo"), 0x131: (2, "Camera")}, "ExifIFD": exif}


def plain_tiff(order, width=31, height=23):
    """Single uncompressed gray strip with no EXIF or padding."""
    def pack(fmt, *values):
        return struct.pack(order + fmt, *values)

    tags = [(256, 4, width), (257, 4, height), (258, 3, 8), (259, 3, 1),
            (262, 3, 1), (273, 4, 8 + 2 + 9 * 12 + 4), (277, 3, 1),
            (278, 4, height), (279, 4, width * height)]
    header = (b"MM" if order == ">" else b"II") + pack("HIH", 42, 8, len(tags))
    directory = b"".join(pack("HHI", tag, kind, 1) + (
        pack("H", value) + bytes(2) if kind == 3 else pack("I", value))
        for tag, kind, value in tags)
    return header + directory + bytes(4) + bytes(i % 256 for i in range(width * height))
