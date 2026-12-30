# SPDX-License-Identifier: Apache-2.0
"""Exercise projection options on a detached document, snapshot and file."""

import contextlib
import io
import math
import runpy
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

from openmeta.python import get_exr_attribute_batch, probe_exr_attribute_batch
from openmeta.python.metatransfer import main as transfer_cli

import openmeta as om

entry = om.metadata_typed_entry
exif = om.metadata_typed_exif_key
native = om.metadata_typed_exr_key
scalar = om.metadata_typed_integer
floating = om.metadata_typed_float
rational = om.metadata_typed_urational
element = om.MetaElementType
standard = om.XmpPortableProfile.Standard


def expect_error(function, *args):
    try:
        function(*args)
    except (ValueError, TypeError, OverflowError):
        return
    raise AssertionError(f"{function.__name__} accepted invalid input")


def ascii_value(text):
    return om.metadata_typed_text(text, om.TextEncoding.Ascii)


def test_native():
    key = native(2, "aperture")
    assert key.part_index == 2 and key.name == "aperture"
    doc = om.create_metadata_store(
        [
            entry(key, floating(element.F32, 2.8)),
            entry(native(2, "rendererScale"), floating(element.F64, 1.25)),
            entry(native(1, "samples"), scalar(element.I32, 128)),
            entry(native(1, "pixelRatio"), om.metadata_typed_srational(3, 2)),
            entry(native(1, "lensModel"), om.metadata_typed_text("prime")),
        ]
    )
    assert doc[0].exr_name == "aperture" and doc[0].exr_part == 2
    opts = om.TransferProjectionOptions()
    opts.exr_mode = om.TransferExrMode.Standard
    opts.loss_policy = om.TransferLossPolicy.Strict
    summary = doc.prepare_exr_attributes(opts)
    assert summary["prepare_status"] == om.TransferStatus.Ok, summary
    assert summary["prepare_property_report"]["omitted"] == 0
    assert all(a["value"] is None for a in summary["exr_attribute_batch"])
    update = om.metadata_typed_set(entry(key, floating(element.F32, 8)))
    edited = doc.edit_metadata_typed([update])
    assert edited[0].value() == 8.0
    assert math.isclose(doc[0].value(), 2.8, rel_tol=1e-6)
    result = edited.prepare_exr_attributes(opts, include_values=True)
    attributes = result["exr_attribute_batch"]
    assert [a["part_index"] for a in attributes] == [1, 1, 1, 2, 2]
    assert {a["name"]: (a["type_name"], a["value"]) for a in attributes} == {
        "aperture": ("float", struct.pack("<f", 8)),
        "rendererScale": ("double", struct.pack("<d", 1.25)),
        "samples": ("int", struct.pack("<i", 128)),
        "pixelRatio": ("rational", struct.pack("<iI", 3, 2)),
        "lensModel": ("string", b"prime"),
    }
    expect_error(native, -1, "test")
    expect_error(native, 0, "a" * 256)
    expect_error(native, True, "test")
    for bad in (math.inf, math.nan, 1e90, 1e-200, True, "12"):
        expect_error(floating, element.F32, bad)
    expect_error(floating, element.I32, 1.0)
    for name in ("compression", "dataWindow", "channels"):
        expect_error(
            om.create_metadata_store, [entry(native(0, name), floating(element.F32, 1))]
        )
    expect_error(
        om.create_metadata_store,
        [entry(exif("exififd", 0x8827), scalar(element.U32, 100000))],
    )
    expect_error(
        om.create_metadata_store, [entry(exif("exififd", 0x829D), rational(0, 1))]
    )


def camera():
    return om.create_metadata_store(
        [
            entry(exif("exififd", 0x829A), rational(1, 125)),
            entry(exif("exififd", 0x829D), rational(28, 10)),
            entry(exif("exififd", 0x8827), scalar(element.U16, 65535)),
            entry(exif("exififd", 0x8830), scalar(element.U16, 3)),
            entry(exif("exififd", 0x8833), scalar(element.U32, 100000)),
            entry(exif("exififd", 0x9003), ascii_value("2026:12:25 11:00:00")),
            entry(exif("exififd", 0x9011), ascii_value("+09:00")),
            entry(exif("exififd", 0x9291), ascii_value("0420")),
            entry(exif("exififd", 0x9206), rational(2, 1)),
            entry(exif("exififd", 0x920A), rational(50, 1)),
            entry(exif("exififd", 0xA434), ascii_value("Example")),
        ]
    )


def test_camera():
    doc = camera()
    packet, status = doc.dump_xmp_portable(profile=standard)
    assert status.status == om.XmpDumpStatus.Ok
    assert b"2026-12-25T11:00:00.0420+09:00" in packet, packet
    assert b"<exifEX:PhotographicSensitivity>65535<" in packet
    assert b"<exifEX:ISOSpeed>100000<" in packet
    packet2, _ = doc.dump_xmp_sidecar(om.XmpSidecarFormat.Portable, profile=standard)
    assert packet2 == packet
    opts = om.TransferProjectionOptions()
    opts.exr_mode = om.TransferExrMode.Standard
    opts.exr_target_part = 3
    opts.exr_focal_length_is_pinhole = True
    opts.exr_subject_distance_is_focus = True
    result = doc.prepare_exr_attributes(opts, include_values=True)
    assert result["prepare_status"] == om.TransferStatus.Ok, result
    attrs = result["exr_attribute_batch"]
    assert all(a["part_index"] == 3 for a in attrs)
    values = {a["name"]: a["value"] for a in attrs}
    assert values["isoSpeed"] == struct.pack("<f", 100000)
    assert values["expTime"] == struct.pack("<f", 1 / 125)
    assert values["utcOffset"] == struct.pack("<f", -32400)
    assert values["focus"] == struct.pack("<f", 2)
    assert values["pinholeFocalLength"] == struct.pack("<f", 50)
    assert values["lensModel"] == b"Example"
    assert values["capDate"] == b"2026:12:25 11:00:00"
    assert result["prepare_property_report"]["omitted"] == 1, result  # fraction
    assert result["prepare_property_report"]["details"][0]["source_entry"] == 7
    opts.exr_mode = om.TransferExrMode.StandardWithText
    fallback = doc.prepare_exr_attributes(opts)
    assert fallback["prepare_property_report"]["omitted"] == 0, fallback
    assert len(fallback["exr_attribute_batch"]) == len(attrs) + 1
    assert sum(a["name"] == "aperture" for a in fallback["exr_attribute_batch"]) == 1


def test_compatibility_packet():
    if not om.build_info()["has_expat"]:
        return
    fields = [
        entry(exif("exififd", tag), scalar(element.U16, value))
        for tag, value in [(0x8827, 500), (0xA001, 1), (0xA405, 21)]
    ]
    fields.extend(
        [
            entry(exif("ifd0", 0x0132), ascii_value("2026:12:24 15:00:00")),
            entry(exif("exififd", 0x9010), ascii_value("+09:00")),
            entry(exif("exififd", 0x9290), ascii_value("120")),
        ]
    )
    doc = om.create_metadata_store(fields)
    old, result = doc.dump_xmp_portable()
    assert result.status == om.XmpDumpStatus.Ok
    assert b"<exif:ISO>500<" in old and b"<exif:ColorSpace>sRGB<" in old
    # Exercise the actual reader before projecting a compatibility packet.
    restored = om.read_bytes(old)
    new, result = restored.dump_xmp_portable(
        include_existing_xmp=True, profile=standard
    )
    assert result.status == om.XmpDumpStatus.Ok
    xml = ET.fromstring(new)
    ex = "{http://ns.adobe.com/exif/1.0/}"
    extended = "{http://cipa.jp/exif/1.0/}"
    assert xml.findtext(".//" + ex + "ColorSpace") == "1"
    assert xml.findtext(".//" + ex + "FocalLengthIn35mmFilm") == "21"
    assert xml.findtext(".//" + extended + "PhotographicSensitivity") == "500"
    assert xml.find(".//" + ex + "ISO") is None
    modified = ".//{http://ns.adobe.com/xap/1.0/}ModifyDate"
    assert xml.findtext(modified) == "2026-12-24T15:00:00.120+09:00"
    assert xml.find(".//" + ex + "OffsetTime") is None
    assert xml.find(".//" + ex + "SubSecTime") is None

    # The TIFF timestamp still owns its companions after an independent edit.
    changed = old.replace(b"<xmp:ModifyDate>2026", b"<xmp:ModifyDate>2025")
    packet, result = om.read_bytes(changed).dump_xmp_portable(
        include_existing_xmp=True, profile=standard
    )
    assert result.status == om.XmpDumpStatus.Ok
    xml = ET.fromstring(packet)
    assert xml.findtext(modified) == "2025-12-24T15:00:00"
    assert (
        xml.findtext(".//{http://ns.adobe.com/tiff/1.0/}DateTime")
        == "2026-12-24T15:00:00.120+09:00"
    )


def jpeg_header():
    # Metadata-only SOF and scan fixture. No pixel decoding is required.
    return bytes.fromhex(
        "ffd8 ffe0 0010 4a46494600 0101 00 0001 0001 0000 "
        "ffc0 0011 08 0002 0003 03 01 2200 02 1101 03 1101 "
        "ffda 000c 03 0100 0211 0311 00 3f00 12 ff00 34 ffd9"
    )


def test_private_jpeg_snapshot(directory):
    def ifd(*rows):
        return (struct.pack("<H", len(rows))
                + b"".join(struct.pack("<HHII", *row) for row in rows)
                + bytes(4))

    def read_entry(tag, payload, count, base=64):
        tiff = b"II*\0\x08\0\0\0" + ifd((0x10F, 2, 8, 38), (0x8769, 4, 1, 46))
        tiff += b"OLYMPUS\0" + ifd((tag, 7, count, base))
        assert len(tiff) == 64
        app1 = b"Exif\0\0" + tiff + payload
        jpeg = jpeg_header()
        return om.read_bytes(
            jpeg[:2] + b"\xff\xe1" + struct.pack(">H", len(app1) + 2) + app1 + jpeg[2:],
            decode_makernote=True,
        )

    # An in-memory snapshot retains the ownership checks from the reader.
    note = b"OLYMP\0\1\0" + ifd((0x207, 2, 6, 96), (0x209, 7, 32, 102))
    identifiers = b"TYPE1\0" + bytes(range(32))
    doc = read_entry(0x927C, bytes(32) + identifiers + bytes(26) + note, len(note), 160)
    snap = doc.build_transfer_source_snapshot()
    dest = directory / "olympus.jpg"
    result = om.transfer_snapshot_file(
        snap, target_bytes=jpeg_header(), edit_target_path="memory.jpg",
        output_path=str(dest), include_xmp_app1=False,
    )
    assert result["overall_status"] == om.TransferStatus.Ok, result
    data = dest.read_bytes()
    base = data.index(b"Exif\0\0") + 6
    assert data[base + 96:base + 134] == identifiers
    assert data[base + 160:base + 160 + len(note)] == note
    after = om.read_bytes(data, decode_makernote=True)
    for tag in (0x207, 0x209):
        original, = doc.find_exif("mk_olympus0", tag)
        copy, = after.find_exif("mk_olympus0", tag)
        assert original.value() == copy.value()

    # The declared 2 x 2 pattern has only two samples.
    malformed = read_entry(0xA302, b"\2\0\2\0\1\2", 6)
    options = om.TransferProjectionOptions()
    options.loss_policy = om.TransferLossPolicy.Preserve
    for budget in (0, 4):
        options.max_omission_details = budget
        failed = om.transfer_snapshot_probe(
            malformed.build_transfer_source_snapshot(), projection=options,
            include_xmp_app1=False,
        )
        assert failed["prepare_code"] == om.PrepareTransferCode.PropertyLoss, failed
        assert failed["prepare_property_report"]["omitted"] == 1
        assert ("[structured exif 0xa302" in failed["prepare_message"]) == bool(budget)


def test_capture_reconciliation(directory):
    def app1(payload):
        return b"\xff\xe1" + struct.pack(">H", len(payload) + 2) + payload

    jpeg = jpeg_header()
    packet = (
        b"http://ns.adobe.com/xap/1.0/\0"
        b'<x:xmpmeta xmlns:x="adobe:ns:meta/">'
        b'<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
        b'<rdf:Description xmlns:tiff="http://ns.adobe.com/tiff/1.0/" '
        b'xmlns:exif="http://ns.adobe.com/exif/1.0/" '
        b'tiff:Make="A&amp;B" exif:FNumber="2.800"/>'
        b"</rdf:RDF></x:xmpmeta>"
    )
    options = om.TransferProjectionOptions()
    options.loss_policy = om.TransferLossPolicy.Preserve
    options.max_omission_details = 0
    for order, bom in (("<", b"II"), (">", b"MM")):
        def ifd(*rows):
            return (struct.pack(order + "H", len(rows))
                    + b"".join(struct.pack(order + "HHII", *row) for row in rows)
                    + bytes(4))

        # A padded ASCII identity, signed FNumber and LONG sensitivity.
        make = b"A&B\0\0\0"
        tiff = bom + struct.pack(order + "HI", 42, 8)
        tiff += ifd((0x010F, 2, 6, 38), (0x8769, 4, 1, 44)) + make
        tiff += ifd((0x829D, 10, 1, 74), (0x8827, 4, 1, 640))
        assert len(tiff) == 74
        exif_segment = app1(b"Exif\0\0" + tiff + struct.pack(order + "ii", 28, 10))
        dest = directory / ("capture-" + bom.decode() + ".jpg")

        def transfer(xmp_packet):
            raw = jpeg[:2] + exif_segment + app1(xmp_packet) + jpeg[2:]
            snap = om.read_bytes(raw).build_transfer_source_snapshot()
            return om.transfer_snapshot_file(
                snap, target_bytes=jpeg, edit_target_path="memory.jpg",
                output_path=str(dest), overwrite_output=True, projection=options,
                xmp_include_existing=True,
            )

        result = transfer(packet)
        assert result["overall_status"] == om.TransferStatus.Ok, result
        data = dest.read_bytes()
        assert data.endswith(jpeg[jpeg.index(b"\xff\xda"):])
        dst = om.read_bytes(data)
        for ifd_name, tag, wire, value in (
            ("ifd0", 0x010F, 2, make),
            ("exififd", 0x829D, 5, (28, 10)),
            ("exififd", 0x8827, 3, 640),
        ):
            field, = dst.find_exif(ifd_name, tag)
            assert (field.wire_type_code, field.value()) == (wire, value)
        assert b"<tiff:Make>A&amp;B</tiff:Make>" in data
        assert b"<exif:FNumber>28/10</exif:FNumber>" in data
        conflict = transfer(packet.replace(b"2.800", b"2.801"))
        assert conflict["prepare_code"] == om.PrepareTransferCode.PropertyLoss, conflict
        assert dest.read_bytes() == data


def test_profile_and_files(directory):
    spec = om.TransferTargetImageSpec()
    spec.has_dimensions, spec.width, spec.height = True, 3, 2
    spec.has_samples_per_pixel, spec.samples_per_pixel = True, 3
    spec.bits_per_sample = [8]
    spec.has_exif_color_space, spec.exif_color_space = True, 1
    options = om.TransferProjectionOptions()
    options.xmp_portable_profile = standard
    facts = options.exif_requirements
    facts.profile = om.MetadataTargetProfile.ExifJpeg
    facts.version = 300
    facts.ycbcr_positioning = 1
    assert options.exif_requirements.version == 300
    assert facts.ycbcr_subsampling == (0, 0)
    dest = directory / "authored.jpg"
    snap = camera().build_transfer_source_snapshot()
    result = om.transfer_snapshot_file(
        snap,
        target_bytes=jpeg_header(),
        edit_target_path="memory.jpg",
        output_path=str(dest),
        projection=options,
        target_image_spec=spec,
    )
    assert result["overall_status"] == om.TransferStatus.Ok, result
    assert result["prepare_status"] == om.TransferStatus.Ok
    assert "prepare_property_report" in result
    data = dest.read_bytes()
    assert data.endswith(jpeg_header()[-7:])
    assert b"2026-12-25T11:00:00.0420+09:00" in data
    assert b"<exif:PixelXDimension>3<" in data
    decoded = om.read_bytes(data)
    tags = {
        (decoded[i].ifd, decoded[i].tag): decoded[i].value()
        for i in range(decoded.entry_count)
        if decoded[i].ifd
    }
    assert tags["exififd", 0x9000] == b"0300"
    assert tags["exififd", 0x9101] == b"\x01\x02\x03\0"
    assert tags["ifd0", 0x0213] == 1
    assert tags["exififd", 0x8833] == 100000
    assert ("ifd0", 0x0102) not in tags
    options = om.TransferProjectionOptions()
    options.exr_mode = om.TransferExrMode.Standard
    options.exr_target_part = 4
    result = om.build_exr_attribute_batch_from_file(
        str(dest),
        include_values=True,
        projection=options,
    )
    assert result["overall_status"] == om.TransferStatus.Ok, result
    attrs = result["exr_attribute_batch"]
    assert any(
        a["part_index"] == 4
        and a["name"] == "aperture"
        and a["value"] == struct.pack("<f", 2.8)
        for a in attrs
    )
    assert "prepare_property_report" in result
    assert (
        get_exr_attribute_batch(dest, projection=options, include_values=True) == attrs
    )
    probe = probe_exr_attribute_batch(dest, projection=options)
    assert probe["prepare_property_report"] == result["prepare_property_report"]
    result = om.transfer_probe(
        str(dest), target_format=om.TransferTargetFormat.Exr, projection=options
    )
    assert result["prepare_status"] == om.TransferStatus.Ok
    assert any(a["part_index"] == 4 for a in result["exr_attribute_summary"])


def test_projection_cli(directory):
    command = [sys.executable, "-Werror"]
    if sys.flags.isolated:
        command.append("-I")
    command.extend(["-m", "openmeta.python.metatransfer"])
    help_text = subprocess.check_output([*command, "--help"], text=True)
    assert "--xmp-profile" in help_text and "--loss-policy" in help_text
    assert "preserve" in help_text
    assert "--preserve-custom-xmp-structures" in help_text
    assert "--xmp-existing-namespace-policy" in help_text
    assert "preserve_custom" in help_text
    assert "--xmp-image-data-unchanged" in help_text
    assert "--jpeg-extended-xmp-max-bytes" in help_text and "--xmp-prefix" in help_text
    frame = directory / "blank.jpg"
    source = directory / "source.jpg"
    output = directory / "cli.jpg"
    frame.write_bytes(jpeg_header())
    # A 16-bit source claim must not enter the 8-bit destination.
    payload = (
        b"Exif\0\0II*\0\x08\0\0\0\x02\0"
        + struct.pack("<HHII", 0x0102, 3, 1, 16)
        + struct.pack("<HHI4s", 0x0131, 2, 4, b"App\0")
        + bytes(4)
    )
    source.write_bytes(
        b"\xff\xd8\xff\xe1" + struct.pack(">H", len(payload) + 2) + payload + jpeg_header()[2:]
    )
    common = ["--no-build-info", "--force", "--target-jpeg", str(frame), "-o", str(output)]
    with contextlib.redirect_stdout(io.StringIO()):
        for profile, spelling in (("standard", b"xmp:CreatorTool"), ("compatibility", b"tiff:Software")):
            assert transfer_cli([*common, "--xmp-profile", profile, str(source)]) == 0
            assert b"<" + spelling + b">App<" in output.read_bytes()
        assert transfer_cli([*common, "--emit-empty-xmp", str(frame)]) == 0
        assert b"http://ns.adobe.com/xap/1.0/" in output.read_bytes()
    previous = output.read_bytes()
    log = io.StringIO()
    with contextlib.redirect_stdout(log):
        status = transfer_cli([
            *common, "--loss-policy", "exact", "--max-omission-details", "0", str(source)
        ])
    assert status == 1 and "code=property_loss" in log.getvalue(), log.getvalue()
    assert "truncated=yes target_image=2" in log.getvalue() and "  omission:" not in log.getvalue()
    assert output.read_bytes() == previous

    # Isolated wheel tests omit the tests directory from the import path.
    helpers = runpy.run_path(str(Path(__file__).with_name("cli_jpeg_extended_xmp_test.py")))
    extended = directory / "custom-xmp"
    extended.mkdir()
    helpers["check"](command, extended, om.build_info()["has_expat"])


def test_exact_projection(directory):
    options = om.TransferProjectionOptions()
    options.xmp_portable_profile = standard
    options.loss_policy = om.TransferLossPolicy.Exact
    doc = om.create_metadata_store([
        entry(exif("exififd", 0xA002), scalar(element.U32, 3)),
        entry(om.metadata_typed_xmp_key("http://purl.org/dc/elements/1.1/", "creator[3]"),
              om.metadata_typed_text("unpublished-creator")),
    ])
    snapshot = doc.build_transfer_source_snapshot()
    dest = directory / "exact.jpg"
    dest.write_bytes(b"existing")
    failed = om.transfer_snapshot_file(
        snapshot, target_bytes=jpeg_header(), edit_target_path="memory.jpg",
        output_path=str(dest), overwrite_output=True, projection=options, xmp_include_existing=True,
    )
    assert failed["prepare_code"] == om.PrepareTransferCode.PropertyLoss, failed
    report = failed["prepare_property_report"]
    assert report["target_image"] == report["omitted"] == report["filtered"] == 2, report
    assert report["reindexed"] == 1 and report["affected_entries"] == 2
    assert report["details"][0]["reason"] == "target_image"
    assert report["details"][1]["route"] == "xmp"
    change = report["details"][2]
    assert change["source_entry"] == 1 and change["reason"] == "reindexed"
    assert change["key"].endswith("creator[3]") and change["output_key"].endswith("creator[1]")
    assert "unpublished-creator" not in repr(report) + failed["prepare_message"]
    assert dest.read_bytes() == b"existing" and not dest.with_suffix(".xmp").exists()

    options.max_omission_details = 0
    spec = om.TransferTargetImageSpec()
    spec.has_dimensions, spec.width, spec.height = True, 3, 2
    failed = om.transfer_snapshot_probe(
        snapshot, target_image_spec=spec, projection=options, xmp_include_existing=True
    )
    assert failed["prepare_code"] == om.PrepareTransferCode.PropertyLoss, failed
    report = failed["prepare_property_report"]
    assert report["target_image"] == report["omitted"] == 0
    assert report["reindexed"] == 1 and report["truncated"] and not report["details"]
    # Disabled XMP input has no selected array path to preserve.
    exif_only = om.transfer_snapshot_probe(
        snapshot, target_image_spec=spec, projection=options, xmp_include_existing=False
    )
    assert exif_only["prepare_status"] == om.TransferStatus.Ok, exif_only
    options.loss_policy = om.TransferLossPolicy.Strict
    ok = om.transfer_snapshot_probe(
        snapshot, target_image_spec=spec, projection=options, xmp_include_existing=True
    )
    assert ok["prepare_status"] == om.TransferStatus.Ok and ok["prepare_property_report"]["reindexed"] == 1


def test_preserve_copied_iptc(directory):
    # A binary version and charset have no XMP mapping. The two UTF-8
    # keywords must survive in both the copied IIM and the generated XMP.
    iim = bytes.fromhex("1c015a00031b2547 1c020000020004") + b"".join(
        b"\x1c\x02\x19" + struct.pack(">H", len(word)) + word
        for word in ("café".encode(), "水".encode())
    )
    irb = b"Photoshop 3.0\0" + b"8BIM\x04\x04\0\0" + struct.pack(">I", len(iim))
    payload = irb + iim + b"\0" * (len(iim) % 2)
    app13 = b"\xff\xed" + struct.pack(">H", 2 + len(payload)) + payload
    jpeg = jpeg_header()
    source = om.read_bytes(jpeg[:2] + app13 + jpeg[2:])
    snapshot = source.build_transfer_source_snapshot()
    options = om.TransferProjectionOptions()
    options.loss_policy = om.TransferLossPolicy.Preserve
    options.max_omission_details = 0
    dest = directory / "preserved-iptc.jpg"
    result = om.transfer_snapshot_file(
        snapshot, target_bytes=jpeg, edit_target_path="memory.jpg",
        output_path=str(dest), projection=options,
    )
    assert result["overall_status"] == om.TransferStatus.Ok, result
    report = result["prepare_property_report"]
    assert report["omitted"] == report["retained_elsewhere"] == 2, report
    assert report["truncated"] and not report["details"]
    written = dest.read_bytes()
    assert app13 in written and written.endswith(jpeg[-7:])
    assert "<rdf:li>café</rdf:li>".encode() in written
    assert "<rdf:li>水</rdf:li>".encode() in written
    failed = om.transfer_snapshot_probe(snapshot, projection=options, include_iptc_app13=False)
    assert failed["prepare_code"] == om.PrepareTransferCode.PropertyLoss, failed


def test_loss(directory):
    entries = [
        entry(
            om.metadata_typed_xmp_key("urn:test:private", name),
            om.metadata_typed_text("never-log-this"),
        )
        for name in ("One", "Two", "Three")
    ]
    doc = om.create_metadata_store(entries)
    options = om.TransferProjectionOptions()
    options.max_omission_details = 1
    result = doc.prepare_exr_attributes(options)
    report = result["prepare_property_report"]
    assert report["omitted"] == report["affected_entries"] == 3
    assert report["truncated"] and len(report["details"]) == 1
    assert result["prepare_warnings"] > 0
    assert "never-log-this" not in repr(report) + result["prepare_message"]
    options.loss_policy = om.TransferLossPolicy.Strict
    options.max_omission_details = 0
    snap = doc.build_transfer_source_snapshot()
    failed = om.transfer_snapshot_probe(
        snap, target_format=om.TransferTargetFormat.Exr, projection=options
    )
    assert failed["prepare_code"] == om.PrepareTransferCode.PropertyLoss, failed
    assert failed["prepare_property_report"]["omitted"] == 3

    # An unmapped private tag can survive in native EXIF. The decision
    # cannot depend on retaining any individual omission details.
    private = om.create_metadata_store([
        entry(exif("exififd", 0xDEAD), scalar(element.U16, 42)),
    ]).build_transfer_source_snapshot()
    options.loss_policy = om.TransferLossPolicy.Preserve
    kept = om.transfer_snapshot_probe(private, projection=options)
    assert kept["prepare_status"] == om.TransferStatus.Ok, kept
    report = kept["prepare_property_report"]
    assert report["omitted"] == report["retained_elsewhere"] == 1, report
    assert report["truncated"] and not report["details"]
    lost = om.transfer_snapshot_probe(private, projection=options, include_exif_app1=False)
    assert lost["prepare_code"] == om.PrepareTransferCode.PropertyLoss, lost
    options.loss_policy = om.TransferLossPolicy.Strict

    # The second custom property loses the scalar claim. Strict preparation
    # must not publish the prepared EXIF block, sidecar or edited JPEG.
    conflict = om.create_metadata_store(
        [
            entries[0],
            entry(entries[0].key, om.metadata_typed_text("conflicting value")),
        ]
    ).build_transfer_source_snapshot()
    dest = directory / "unchanged.jpg"
    dest.write_bytes(b"original")
    failed = om.transfer_snapshot_file(
        conflict,
        target_bytes=jpeg_header(),
        edit_target_path="memory.jpg",
        output_path=str(dest),
        overwrite_output=True,
        projection=options,
        xmp_include_existing=True,
        xmp_existing_namespace_policy=om.XmpExistingNamespacePolicy.PreserveCustom,
    )
    assert failed["prepare_code"] == om.PrepareTransferCode.PropertyLoss, failed
    assert failed["overall_status"] != om.TransferStatus.Ok
    assert dest.read_bytes() == b"original"
    assert not dest.with_suffix(".xmp").exists()
    expect_error(om.metadata_typed_exr_key, 0, "a\0b")


if __name__ == "__main__":
    test_native()
    test_camera()
    test_compatibility_packet()
    with tempfile.TemporaryDirectory() as temp:
        test_private_jpeg_snapshot(Path(temp))
        test_capture_reconciliation(Path(temp))
        test_profile_and_files(Path(temp))
        test_loss(Path(temp))
        test_preserve_copied_iptc(Path(temp))
        test_exact_projection(Path(temp))
        test_projection_cli(Path(temp))
