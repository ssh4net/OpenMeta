# SPDX-License-Identifier: Apache-2.0
"""GPS authoring, exact conversion, and selective image editing with no third-party Python modules."""

import math
import random
import struct
import tempfile
import zlib
from fractions import Fraction
from pathlib import Path

import openmeta as om


K = om.MetadataCreationFieldKind
POSITION = dict(latitude_deg=38.7177288896667, longitude_deg=-9.1242616291111,
                second_decimals=7, altitude_above_sea_level_m=-33.05, altitude_decimals=2)
XMP = (b'<r:RDF xmlns:r="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
       b'<r:Description r:about="" xmlns:p="urn:photo" p:Title="Keep &amp; retain" '
       b'xmlns:g="http://ns.adobe.com/exif/1.0/" g:GPSLatitude="1,30N">'
       b'<g:GPSLongitude>2,15W</g:GPSLongitude></r:Description></r:RDF>')


def expect_error(function, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except (TypeError, ValueError, OverflowError):
        return
    raise AssertionError(f"{function.__name__} accepted invalid arguments")


def expected_dms(degrees, digits):
    scale = 10 ** digits
    ticks = round(Fraction.from_float(abs(degrees)) * 3600 * scale)
    minutes, remainder = divmod(ticks, 60 * scale)
    degree, minute = divmod(minutes, 60)
    return degree, minute, Fraction(remainder, scale)


def test_angles():
    rnd = random.Random(20261225)
    for kind, limit, refs in ((K.GpsLatitude, 90, "NS"), (K.GpsLongitude, 180, "EW")):
        for precision in range(8):
            cases = [0.0, -0.0, 0.03125, -0.09375, float(limit), -float(limit),
                     math.nextafter(float(limit), 0.0), math.nextafter(0.0, -1.0)]
            cases.extend(rnd.uniform(-limit, limit) for _ in range(32))
            for value in cases:
                a = om.metadata_creation_angle(kind, value, precision).gps_angle
                assert a.valid
                assert a.hemisphere == refs[math.copysign(1, value) < 0]
                assert (a.degrees, a.minutes, Fraction(a.seconds.numer, a.seconds.denom)) == expected_dms(value, precision)
                assert math.gcd(a.seconds.numer, a.seconds.denom) == 1
        for bad in (math.nextafter(float(limit), math.inf), math.nan, math.inf):
            expect_error(om.metadata_creation_angle, kind, bad, 7)
    expect_error(om.metadata_creation_angle, K.Title, 1.0, 2)
    expect_error(om.metadata_creation_angle, K.GpsLongitude, 0.0, 8)
    expect_error(om.metadata_creation_angle_dms, K.GpsLatitude, 1, 60, 0, 1, "N")
    expect_error(om.metadata_creation_angle_dms, K.GpsLatitude, 1, 20, 1, 3, "N")
    expect_error(om.metadata_creation_altitude_rational, 2, 1, 2)
    expect_error(om.metadata_creation_altitude, 1e20, 2)
    expect_error(om.metadata_creation_direction, 360, 1, "T")
    expect_error(om.metadata_creation_direction, 3, 1, "U")


def gps_tags(doc):
    return {doc[i].tag: doc[i].value() for i in range(doc.entry_count) if doc[i].ifd == "gpsifd"}


def test_logical_fields():
    altitude = om.metadata_creation_altitude_rational(1322, 40, 1)
    assert altitude.gps_altitude.magnitude.numer == 661 and altitude.gps_altitude.reference == 1
    direction = om.metadata_creation_direction(91, 2, "M")
    assert direction.gps_direction.degrees.denom == 2 and direction.gps_direction.reference == "M"
    source = om.create_metadata([
        om.metadata_creation_angle(K.GpsLatitude, -0.0, 7),
        om.metadata_creation_angle_dms(K.GpsLongitude, 9, 7, 217, 8, "W"),
        altitude, direction,
        om.metadata_creation_text(K.GpsTimestamp, "2024-03-01T00:30:12.125+01:00"),
        om.metadata_creation_urational(K.GpsHorizontalError, 5, 2),
        om.metadata_creation_text(K.GpsMapDatum, "WGS-84"),
        om.metadata_creation_u32(K.FocalLengthIn35mmFilm, 35),
    ])
    assert source.entry_count == 10 and source.translation_result is None
    assert source[9].xmp_path == "FocalLengthIn35mmFilm"
    doc = source.translate_gps_metadata()
    assert doc.translation_result["groups_translated"] == 3
    assert doc.translation_result["entries_added"] == 7
    tags = gps_tags(doc)
    assert tags[1] == b"S" and tags[3] == b"W" and tags[4][2] == (217, 8)
    assert tags[5] == 1 and tags[6] == (661, 20)
    doc = doc.translate_gps_navigation_metadata()
    tags = gps_tags(doc)
    assert tags[16] == b"M" and tags[17] == (91, 2)
    assert tags[29] == b"2024:02:29" and tags[7] == [(23, 1), (30, 1), (97, 8)]
    doc = doc.translate_gps_quality_metadata().translate_gps_text_metadata()
    assert gps_tags(doc)[31] == (5, 2) and gps_tags(doc)[18] == b"WGS-84"
    doc = doc.translate_capture_additional_metadata()
    assert any(doc[i].ifd == "exififd" and doc[i].tag == 0xA405 and doc[i].value() == 35
               for i in range(doc.entry_count))

    modified = source.edit_metadata([
        om.metadata_edit_set(om.metadata_creation_altitude(12.5, 1)),
        om.metadata_edit_remove(K.GpsImageDirection),
    ])
    assert gps_tags(modified.translate_gps_metadata())[6] == (25, 2)
    packet, _ = modified.dump_xmp_portable(include_existing_xmp=True)
    # The existing portable writer still normalizes this name for compatibility.
    assert b"GPSImgDirection" not in packet and b"FocalLengthIn35mmFormat" in packet
    assert gps_tags(source.translate_gps_metadata())[6] == (661, 20)


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def png(xmp=b"", compressed=False, exif=b""):
    header = chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 0, 0, 0, 0))
    metadata = b""
    if xmp:
        body = zlib.compress(xmp) if compressed else xmp
        metadata = chunk(b"iTXt", b"XML:com.adobe.xmp\0" + bytes([compressed, 0]) + b"en\0title\0" + body)
    if exif:
        metadata += chunk(b"eXIf", exif)
    return (b"\x89PNG\r\n\x1a\n" + header + metadata
            + chunk(b"IDAT", zlib.compress(b"\0\x63")) + chunk(b"IEND", b""))


def jpeg(xmp=b""):
    metadata = b""
    if xmp:
        data = b"http://ns.adobe.com/xap/1.0/\0" + xmp
        metadata = b"\xff\xe1" + struct.pack(">H", len(data) + 2) + data
    return (b"\xff\xd8\xff\xe0\x00\x10JFIF\0\x01\x01\0\0\x01\0\x01\0\0" + metadata
            + b"\xff\xda\x00\x08\x01\x01\0\0?\0\x12\xff\x00\xa5\xff\xd0\x31\xff\xd9")


def tiff(xmp=b""):
    # A one-pixel TIFF. Offsets in the original image must stay valid after editing.
    n = 10 if xmp else 9
    pixel = 8 + 2 + n * 12 + 4
    entries = [(256, 4, 1, 1), (257, 4, 1, 1), (258, 3, 1, 8), (259, 3, 1, 1),
               (262, 3, 1, 1), (273, 4, 1, pixel), (277, 3, 1, 1), (278, 4, 1, 1), (279, 4, 1, 1)]
    if xmp:
        entries.append((700, 1, len(xmp), pixel + 2))
    return (b"II*\0" + struct.pack("<IH", 8, n) + b"".join(struct.pack("<HHII", *e) for e in entries)
            + b"\0\0\0\0\x63\0" + xmp)


def check_position(data):
    doc = om.read_bytes(data)
    tags = gps_tags(doc)
    assert tags[0] == [2, 3, 0, 0]
    assert (tags[1], tags[3], tags[5], tags[6]) == (b"N", b"W", 1, (661, 20))
    for tag, axis in ((2, "latitude_deg"), (4, "longitude_deg")):
        assert tuple(Fraction(*x) for x in tags[tag]) == expected_dms(POSITION[axis], 7)
    query = doc.resolve_metadata_concept(om.MetadataConceptKind.Gps)
    assert query["found"]
    for axis in ("latitude", "longitude"):
        c = next(item for item in query["candidates"] if item["role_name"] == axis)
        assert abs(c["numeric"][0] - POSITION[axis + "_deg"]) < 1.5e-11


def test_carriers(directory):
    for extension, factory in (("jpg", jpeg), ("png", png), ("tif", tiff)):
        original = factory()
        data, result = om.edit_gps_position_bytes(original, **POSITION)
        assert result.ok and result.changed, (extension, result.message)
        assert result.native_added == 7 and result.output_size == len(data)
        assert b"rdf-syntax" not in data
        check_position(data)
        if extension == "jpg":
            assert data.startswith(original[:20]) and data.endswith(original[20:])
        elif extension == "png":
            assert data.startswith(original[:33]) and data.endswith(original[33:])
        else:
            assert data[8:len(original)] == original[8:]

        src = directory / ("source." + extension)
        dest = directory / ("output." + extension)
        src.write_bytes(original)
        sidecar = src.with_suffix(".xmp")
        sidecar.write_bytes(XMP)
        result = om.edit_gps_position_file(str(src), output_path=str(dest), **POSITION)
        assert result.ok and result.status_name == "ok" and dest.read_bytes() == data
        assert om.read(str(dest)).entry_count == om.read_bytes(data).entry_count
        assert sidecar.read_bytes() == XMP and src.read_bytes() == original
        result = om.edit_gps_position_file(str(src), output_path=str(dest), **POSITION)
        assert result.status == om.GpsEditStatus.OutputExists and not result.changed
        assert dest.read_bytes() == data
        result = om.edit_gps_position_file(str(dest), output_path=str(dest), overwrite_output=True, **POSITION)
        assert result.ok and not result.changed and result.native_unchanged == 7
        result = om.edit_gps_position_file(str(dest), output_path=str(dest),
                                           overwrite_output=True, remove_altitude=True)
        assert result.ok and result.native_removed == 2
        assert set(gps_tags(om.read(str(dest)))) == {0, 1, 2, 3, 4}
        result = om.edit_gps_position_file(str(src), output_path=str(dest),
                                           max_output_bytes=1, overwrite_output=True, **POSITION)
        assert result.status == om.GpsEditStatus.LimitExceeded and not result.changed
        assert set(gps_tags(om.read(str(dest)))) == {0, 1, 2, 3, 4}

        with_packet = factory(XMP)
        refused, result = om.edit_gps_position_bytes(with_packet, **POSITION)
        assert not refused and not result.ok
        if not om.build_info()["has_expat"]:
            assert result.status == om.GpsEditStatus.Unsupported
            continue
        assert result.status == om.GpsEditStatus.XmpConflict and result.xmp_conflicts == 2
        synced, result = om.edit_gps_position_bytes(with_packet, xmp_policy=om.GpsXmpPolicy.SyncExisting, **POSITION)
        assert result.ok and result.xmp_updated == 2, (extension, result.message)
        assert b'p:Title="Keep &amp; retain"' in synced
        if extension == "png":
            assert b"en\0title\0" in synced
        again, result = om.edit_gps_position_bytes(synced, **POSITION)
        assert result.ok and result.xmp_unchanged == 2 and not result.changed and again == synced
        removed, result = om.edit_gps_position_bytes(synced, remove_position=True, xmp_policy=om.GpsXmpPolicy.SyncExisting)
        assert result.ok and result.xmp_removed == 2
        assert set(gps_tags(om.read_bytes(removed))) == {0, 5, 6}
        _, result = om.edit_gps_position_bytes(removed, remove_position=True)
        assert result.ok and not result.changed
    assert not list(directory.glob("*.openmeta-tmp-*"))


def test_failures():
    if om.build_info()["has_expat"]:
        # A larger iTXt shifts the self-contained eXIf chunk in this layout.
        source = png(XMP, exif=tiff())
        data, result = om.edit_gps_position_bytes(
            source, xmp_policy=om.GpsXmpPolicy.SyncExisting, **POSITION)
        assert result.ok and result.xmp_updated == 2
        assert data.index(b"eXIf") > source.index(b"eXIf")
        check_position(data)
        again, result = om.edit_gps_position_bytes(data, **POSITION)
        assert result.ok and not result.changed and again == data
    expect_error(om.edit_gps_position_bytes, jpeg(), latitude_deg=0, second_decimals=1)
    expect_error(om.edit_gps_position_bytes, jpeg(), latitude_deg=0, longitude_deg=0)
    expect_error(om.edit_gps_position_bytes, jpeg(), altitude_above_sea_level_m=0)
    expect_error(om.edit_gps_position_bytes, jpeg(), remove_position=True, **POSITION)
    expect_error(om.edit_gps_position_file, "test\0.jpg", output_path="out.jpg", **POSITION)
    for policy in (om.GpsXmpPolicy.FailOnConflict, om.GpsXmpPolicy.SyncExisting):
        data, result = om.edit_gps_position_bytes(png(XMP, True), xmp_policy=policy, **POSITION)
        assert not data and result.status == om.GpsEditStatus.Unsupported
    data, result = om.edit_gps_position_bytes(jpeg(), max_file_bytes=1, **POSITION)
    assert not data and result.status == om.GpsEditStatus.LimitExceeded
    data, result = om.edit_gps_position_bytes(b"unsupported", **POSITION)
    assert not data and result.status == om.GpsEditStatus.Unsupported
    data, result = om.edit_gps_position_bytes(jpeg(), latitude_deg=math.nan, longitude_deg=0, second_decimals=2)
    assert not data and result.status == om.GpsEditStatus.InvalidArgument


if __name__ == "__main__":
    assert om.GPS_POSITION_EDIT_CONTRACT_VERSION == 1
    test_angles()
    test_logical_fields()
    with tempfile.TemporaryDirectory() as root:
        test_carriers(Path(root))
    test_failures()
