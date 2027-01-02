# SPDX-License-Identifier: Apache-2.0
"""Check logical editing, custom namespace selection and repeat transfers."""

import struct
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

import openmeta as om

K = om.MetadataCreationFieldKind
CUSTOM = om.XmpExistingNamespacePolicy.PreserveCustom
URI = "urn:studio:render"
SOURCE = "http://cv.iptc.org/newscodes/digitalsourcetype/digitalCreation"
TEXT = om.metadata_creation_text
RATIO = om.metadata_creation_urational
JPEG = bytes.fromhex(
    "ffd8 fffe 0006 6b656570 "
    "ffc0 0011 08 0002 0003 03 01 2200 02 1101 03 1101 "
    "ffda 000c 03 0100 0211 0311 00 3f00 12 ff00 34 ffd9"
)
TIFF = b"II*\0" + struct.pack("<IHHHIII", 8, 1, 0x0100, 4, 1, 3, 0)


def expect_invalid(function, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except (ValueError, TypeError):
        return
    raise AssertionError(f"Expected rejection by {function.__name__}")


def custom_entry():
    return om.metadata_typed_entry(
        om.metadata_typed_xmp_key(URI, "Samples"), om.metadata_typed_text("256")
    )


def camera():
    logical = om.create_metadata(
        [
            TEXT(K.LensMake, "Studio"),
            TEXT(K.LensModel, "Studio 35"),
            RATIO(K.SubjectDistance, 7, 2),
            TEXT(K.DigitalSourceType, SOURCE),
            TEXT(K.CreateDate, "2026-12-25T11:02:03.0410+05:30"),
            TEXT(K.DateTimeOriginal, "2026-12-24T21:04:05.000123456-04:30"),
            TEXT(K.ModifyDate, "2026-12-25T18:19:20.07Z"),
        ]
    )
    return logical.edit_metadata_typed([om.metadata_typed_add(custom_entry())])


def translated(document):
    # IPTC-IIM creation time has no subsecond field.
    return (
        document.translate_creation_dates(create_date_to_iptc_digital_creation=False)
        .translate_technical_metadata()
        .translate_camera_text_metadata()
        .translate_capture_rational_metadata()
    )


def native_values(document):
    return {entry.tag: entry.value() for entry in document if entry.tag is not None}


def test_thermal_privacy():
    # A GPS record and an unrelated raw sample share one FLIR APP1.
    stream = bytearray(176)
    stream[:4] = b"FFF\0"
    struct.pack_into(">III", stream, 20, 100, 64, 2)
    struct.pack_into(">H10xII", stream, 64, 0x2B, 128, 32)
    struct.pack_into(">H10xII", stream, 96, 1, 160, 16)
    stream[128:160] = b"G" * 32
    stream[160:] = b"T" * 16
    prefix = b"FLIR\0\1\0\0"
    payload = prefix + stream
    marker = b"\xff\xe1" + struct.pack(">H", len(payload) + 2)
    target = JPEG[:2] + marker + payload + JPEG[2:]
    snapshot = camera().build_transfer_source_snapshot()
    projection = om.TransferProjectionOptions()
    projection.omit_gps = True
    result = om.unsafe_transfer_snapshot_probe(
        snapshot,
        target_format=om.TransferTargetFormat.Jpeg,
        target_bytes=target,
        include_edited_bytes=True,
        projection=projection,
    )
    assert result["overall_status"] == om.TransferStatus.Ok
    assert result["redact_jpeg_flir_gps"]
    assert not result["redact_jpeg_flir_serials"]
    assert not result["redact_tiff_gps"] and not result["redact_tiff_personal"]
    stream[64:96] = bytes(32)
    stream[128:160] = bytes(32)
    assert marker + prefix + stream in result["edited_bytes"]
    assert payload not in result["edited_bytes"]

    artist = b"Old artist\0"
    target = b"II*\0" + struct.pack("<IHHHIII", 8, 1, 0x013B, 2, len(artist), 26, 0)
    projection.omit_personal = True
    result = om.unsafe_transfer_snapshot_probe(
        snapshot,
        target_format=om.TransferTargetFormat.Tiff,
        target_bytes=target + artist,
        include_edited_bytes=True,
        projection=projection,
    )
    assert result["overall_status"] == om.TransferStatus.Ok
    assert result["redact_tiff_gps"] and result["redact_tiff_personal"]
    assert not result["redact_jpeg_flir_gps"]
    assert artist not in result["edited_bytes"]


def test_chunk_privacy_decisions():
    snapshot = om.create_metadata([]).build_transfer_source_snapshot()
    for fmt in (om.TransferTargetFormat.Png, om.TransferTargetFormat.Webp):
        png = fmt == om.TransferTargetFormat.Png
        projection = om.TransferProjectionOptions()
        projection.omit_personal = projection.omit_gps = True
        for exif, xmp in ((False, False), (True, False), (False, True)):
            projection.remove_missing_exif = exif
            projection.remove_missing_xmp = xmp
            result = om.transfer_snapshot_probe(
                snapshot, target_format=fmt, projection=projection
            )
            assert result["prepare_status"] == om.TransferStatus.Ok
            assert result["require_chunk_exif_action"]
            assert result["require_chunk_xmp_action"]
            assert result["remove_existing_exif"] == exif
            assert result["remove_existing_xmp"] == xmp
            assert result["redact_png_gps"] == png
            assert result["redact_png_personal"] == png
            assert result["redact_png_iptc"] == png
            # A fresh emit has no destination from which to remove a carrier.
            if exif or xmp:
                assert result["overall_status"] == om.TransferStatus.Unsupported
        refused = om.transfer_snapshot_probe(
            snapshot, target_format=fmt, projection=projection, include_xmp_app1=False
        )
        assert refused["prepare_status"] == om.TransferStatus.InvalidArgument

    for fmt in (
        om.TransferTargetFormat.Psd,
        om.TransferTargetFormat.Jp2,
        om.TransferTargetFormat.Jxl,
        om.TransferTargetFormat.Avif,
    ):
        projection = om.TransferProjectionOptions()
        projection.omit_personal = True
        result = om.transfer_snapshot_probe(
            snapshot, target_format=fmt, projection=projection
        )
        assert result["prepare_status"] == om.TransferStatus.Ok
        assert result["require_chunk_exif_action"]
        assert result["require_chunk_xmp_action"]
        assert result["require_chunk_iptc_action"] == (fmt == om.TransferTargetFormat.Psd)
        assert result["require_jumbf_action"] == (fmt != om.TransferTargetFormat.Psd)


def test_projected_time_writeback():
    snapshot = om.create_named_metadata(
        [("ExifIFD:DateTimeOriginal", "2024:01:02 03:04:05"),
         ("GPS:GPSDateStamp", "2024:01:02"),
         ("GPS:GPSTimeStamp", "03:04:05.25Z")]
    ).build_transfer_source_snapshot()
    for mode in (om.XmpWritebackMode.EmbeddedAndSidecar, om.XmpWritebackMode.SidecarOnly):
        result = om.unsafe_transfer_snapshot_probe(
            snapshot,
            target_format=om.TransferTargetFormat.Jpeg,
            target_bytes=JPEG,
            include_edited_bytes=True,
            xmp_writeback_mode=mode,
            time_patches={"DateTimeOriginal": "2029:12:31 18:54:20",
                          "GpsDateStamp": "2029:12:31",
                          "GpsTimeStamp": "17:54:20.75Z"},
            time_patch_require_slot=True,
        )
        assert result["overall_status"] == om.TransferStatus.Ok
        assert result["time_patch_patched_slots"] == 3
        image = result["edited_bytes"]
        packet = result["xmp_sidecar_output"]
        assert b"2029:12:31 18:54:20" in image
        assert b"2024" not in image and b"2024" not in packet
        assert (packet in image) == (mode == om.XmpWritebackMode.EmbeddedAndSidecar)
        assert ET.fromstring(packet).findtext(
            ".//{http://ns.adobe.com/exif/1.0/}DateTimeOriginal"
        ) == "2029-12-31T18:54:20"
        assert ET.fromstring(packet).findtext(
            ".//{http://ns.adobe.com/exif/1.0/}GPSTimeStamp"
        ) == "2029-12-31T17:54:20.75Z"
        gps = om.read_bytes(image).find_exif("gpsifd", 0x0007)
        assert len(gps) == 1 and list(gps[0].value()) == [(17, 1), (54, 1), (83, 4)]
        assert b"2029:12:31" in image

    rejected = om.unsafe_transfer_snapshot_probe(
        snapshot, target_format=om.TransferTargetFormat.Jpeg, target_bytes=JPEG,
        include_edited_bytes=True, time_patch_require_slot=True,
        time_patches={"GpsDateStamp": "2029:12:31", "GpsTimeStamp": "17:63:42"},
    )
    assert rejected["time_patch_patched_slots"] == 0
    assert rejected["overall_status"] == om.TransferStatus.InvalidArgument
    assert not rejected["edited_bytes"]


def test_logical_fields():
    assert om.METADATA_CREATION_CONTRACT_VERSION == 3
    assert om.METADATA_EDITING_CONTRACT_VERSION == 3
    original = camera()
    values = native_values(translated(original))
    expected = {
        0xA433: b"Studio",
        0xA434: b"Studio 35",
        0x9206: (7, 2),
        0x9004: b"2026:12:25 11:02:03",
        0x9012: b"+05:30",
        0x9292: b"0410",
        0x9003: b"2026:12:24 21:04:05",
        0x9011: b"-04:30",
        0x9291: b"000123456",
        0x0132: b"2026:12:25 18:19:20",
        0x9010: b"+00:00",
        0x9290: b"07",
    }
    assert values == expected, values
    edited = original.edit_metadata(
        [
            om.metadata_edit_set(TEXT(K.LensModel, "Studio 50")),
            om.metadata_edit_set(RATIO(K.SubjectDistance, 3, 2)),
            om.metadata_edit_remove(K.LensMake),
            om.metadata_edit_remove(K.DigitalSourceType),
        ]
    )
    packet, _ = edited.dump_xmp_portable(include_existing_xmp=True)
    assert b"Studio 50" in packet and b"Studio 35" not in packet
    assert b"LensMake" not in packet and b"DigitalSourceType" not in packet
    assert b"3/2" in packet
    bad = [
        TEXT(K.DigitalSourceType, "digitalCreation"),
        TEXT(K.DigitalSourceType, SOURCE + "/wrong"),
        TEXT(K.CreateDate, "2025-02-29"),
        TEXT(K.ModifyDate, "2026-12-25T09:08:07.1234567890Z"),
        TEXT(K.DateTimeOriginal, "2026-12-25T09:08:07+09:60"),
        RATIO(K.SubjectDistance, 0, 1),
        RATIO(K.SubjectDistance, 0xFFFFFFFF, 2),
    ]
    for field in bad:
        expect_invalid(om.create_metadata, [field])
        expect_invalid(
            original.edit_metadata,
            [
                om.metadata_edit_set(TEXT(K.LensMake, "Changed")),
                om.metadata_edit_set(field),
            ],
        )
    assert native_values(translated(original)) == expected


def test_print_resolution_translation():
    assert om.METADATA_PRINT_RESOLUTION_TRANSLATION_CONTRACT_VERSION == 1
    assert om.METADATA_PRINT_RESOLUTION_TRANSLATION_MAX_ADDED_ENTRIES == 3
    namespace = "http://ns.adobe.com/tiff/1.0/"
    key = om.metadata_typed_xmp_key
    entry = om.metadata_typed_entry
    add = om.metadata_typed_add
    text = om.metadata_typed_text
    source = om.create_metadata_store([]).edit_metadata_typed(
        [
            add(entry(key(namespace, "XResolution"), text("30000/101"))),
            add(entry(key(namespace, "YResolution"), text("90.125"))),
            add(entry(key(namespace, "ResolutionUnit"), text("3"))),
        ]
    )
    translated = source.translate_print_resolution_metadata()
    assert native_values(translated) == {
        0x011A: (30000, 101),
        0x011B: (721, 8),
        0x0128: 3,
    }
    assert translated.translation_result == {
        "family": "print_resolution",
        "source_properties": 3,
        "groups_translated": 1,
        "groups_preserved": 0,
        "groups_unchanged": 0,
        "entries_added": 3,
        "entries_updated": 0,
        "entries_removed": 0,
    }
    repeated = translated.translate_print_resolution_metadata()
    assert repeated.translation_result["groups_unchanged"] == 1
    assert repeated.translation_result["entries_added"] == 0
    assert native_values(repeated) == native_values(translated)

    clean = om.create_metadata_store(
        [
            entry(key(namespace, "XResolution"), text("180/7")),
            entry(key(namespace, "YResolution"), text("450/13")),
            entry(key(namespace, "ResolutionUnit"), text("2")),
        ]
    )
    all_sources = clean.translate_print_resolution_metadata(
        source_mode=om.MetadataTechnicalTranslationSourceMode.All
    )
    assert native_values(all_sources) == {
        0x011A: (180, 7),
        0x011B: (450, 13),
        0x0128: 2,
    }
    assert om.tiff_resolution_unit_name(2) == "inches"

    invalid = om.create_metadata_store(
        [
            entry(key(namespace, "XResolution"), text("180/7")),
            entry(key(namespace, "YResolution"), text("450/13")),
            entry(key(namespace, "ResolutionUnit"), text("4")),
        ]
    )
    try:
        invalid.translate_print_resolution_metadata(
            source_mode=om.MetadataTechnicalTranslationSourceMode.All
        )
    except ValueError as error:
        assert "tiff_resolution_unit" in str(error)
    else:
        raise AssertionError("invalid XMP resolution unit was accepted")


def test_prefixes():
    doc = camera()
    options = {"include_existing_xmp": True, "existing_namespace_policy": CUSTOM}
    default, _ = doc.dump_xmp_portable(**options)
    assert b"omns1:Samples" in default
    mapping = {URI: "studio"}
    packet, _ = doc.dump_xmp_portable(preferred_prefixes=mapping, **options)
    other, _ = doc.dump_xmp_sidecar(
        om.XmpSidecarFormat.Portable, preferred_prefixes=mapping, **options
    )
    assert packet == other
    assert b"<studio:Samples>256</studio:Samples>" in packet
    xml = ET.fromstring(packet)
    assert xml.findtext(f".//{{{URI}}}Samples") == "256"
    assert (
        xml.findtext(
            ".//{http://iptc.org/std/Iptc4xmpExt/2008-02-29/}DigitalSourceType"
        )
        == SOURCE
    )
    assert doc.dump_xmp_portable(**options)[0] == default
    filtered, _ = doc.dump_xmp_portable(
        include_existing_xmp=True, preferred_prefixes=mapping
    )
    assert URI.encode() not in filtered and b"Samples" not in filtered

    projection = om.TransferProjectionOptions()
    projection.xmp_preferred_prefixes = mapping
    mapping[URI] = "edited"
    projection.xmp_preferred_prefixes[URI] = "modified"
    assert projection.xmp_preferred_prefixes == {URI: "studio"}
    for invalid in (
        {URI: 1},
        {1: "prefix"},
        {URI: "p" * 65},
        {"a" * 4097: "p"},
        {f"urn:test:{n}": f"p{n}" for n in range(65)},
        [(URI, "studio")],
    ):
        expect_invalid(setattr, projection, "xmp_preferred_prefixes", invalid)
        assert projection.xmp_preferred_prefixes == {URI: "studio"}
        expect_invalid(doc.dump_xmp_portable, preferred_prefixes=invalid, **options)
    for invalid in (
        {URI: "xMlData"},
        {URI: "rdf"},
        {URI: "bad:prefix"},
        {URI: "p", "urn:b": "p"},
    ):
        expect_invalid(doc.dump_xmp_portable, preferred_prefixes=invalid, **options)


def transfer(directory, doc, target, fmt, projection, suffix, **options):
    dest = directory / suffix
    result = om.transfer_snapshot_file(
        doc.build_transfer_source_snapshot(),
        target_format=fmt,
        target_bytes=target,
        edit_target_path="input" + dest.suffix,
        output_path=str(dest),
        projection=projection,
        xmp_include_existing=True,
        xmp_existing_namespace_policy=CUSTOM,
        **options,
    )
    assert result["overall_status"] == om.TransferStatus.Ok, result
    return dest.read_bytes()


def test_transfer(directory):
    empty = om.create_metadata([])
    projection = om.TransferProjectionOptions()
    jpeg = om.TransferTargetFormat.Jpeg
    tiff = om.TransferTargetFormat.Tiff
    assert transfer(directory, empty, JPEG, jpeg, projection, "unchanged.jpg") == JPEG
    assert transfer(directory, empty, TIFF, tiff, projection, "unchanged.tif") == TIFF
    unicode_name = "写真-č-📷.tif"
    assert transfer(directory, empty, TIFF, tiff, projection, unicode_name) == TIFF
    reopened = om.read(str(directory / unicode_name))
    assert reopened.file_size == len(TIFF)
    del reopened
    projection.emit_empty_xmp = True
    seeded = transfer(directory, empty, JPEG, jpeg, projection, "packet.jpg")
    assert len(seeded) > len(JPEG) and b"xmpmeta" in seeded
    projection.emit_empty_xmp = False
    assert (
        transfer(directory, empty, seeded, jpeg, projection, "retained.jpg") == seeded
    )
    projection.xmp_portable_profile = om.XmpPortableProfile.Standard
    projection.xmp_preferred_prefixes = {URI: "studio"}
    doc = translated(camera())
    first = transfer(directory, doc, TIFF, tiff, projection, "first.tif")
    assert b"<studio:Samples>256</studio:Samples>" in first
    assert b"2026-12-25T11:02:03.0410+05:30" in first
    assert len(first) > len(TIFF)
    second = transfer(directory, doc, first, tiff, projection, "second.tif")
    third = transfer(directory, doc, second, tiff, projection, "third.tif")
    assert first == second == third
    assert native_values(om.read_bytes(third))[0x9206] == (7, 2)
    # Replacing a complete time with local seconds must remove stale
    # offset and fraction companions from all three native groups.
    local = doc.edit_metadata(
        [
            om.metadata_edit_set(TEXT(field, "2026-12-25T19:20:21"))
            for field in (K.DateTimeOriginal, K.CreateDate, K.ModifyDate)
        ]
    )
    local = local.translate_creation_dates(
        create_date_to_iptc_digital_creation=False,
        conflict_policy=om.MetadataDateTranslationConflictPolicy.ReplaceExisting,
    ).translate_technical_metadata(
        conflict_policy=om.MetadataTechnicalTranslationConflictPolicy.ReplaceExisting,
    )
    seconds = transfer(directory, local, third, tiff, projection, "seconds.tif")
    native = native_values(om.read_bytes(seconds))
    for tag in (0x9003, 0x9004, 0x0132):
        assert native[tag] == b"2026:12:25 19:20:21"
    assert set(native).isdisjoint({0x9010, 0x9011, 0x9012, 0x9290, 0x9291, 0x9292})
    assert b".0410+05:30" not in native[700] and b".000123456-04:30" not in native[700]
    assert (
        transfer(directory, local, seconds, tiff, projection, "repeated.tif") == seconds
    )

    projection.xmp_preferred_prefixes = {URI: "render"}
    changed = transfer(directory, doc, third, tiff, projection, "changed.tif")
    assert b"<render:Samples>256</render:Samples>" in changed
    assert b"<studio:Samples>" not in changed
    assert transfer(directory, doc, changed, tiff, projection, "final.tif") == changed

    projection.xmp_preferred_prefixes = {URI: "rdf"}
    destination = directory / "unchanged.jpg"
    failed = om.transfer_snapshot_file(
        doc.build_transfer_source_snapshot(),
        target_format=jpeg,
        target_bytes=JPEG,
        output_path=str(destination),
        overwrite_output=True,
        xmp_include_existing=True,
        xmp_existing_namespace_policy=CUSTOM,
        projection=projection,
    )
    assert failed["prepare_status"] == om.TransferStatus.InvalidArgument
    assert "prefix" in failed["prepare_message"]
    assert destination.read_bytes() == JPEG


def test_backing_dng_identity(directory):
    # A 2 x 2 CFA strip with a native lens model and no native lens make.
    # The backing DNG owns both the present value and the absent field.
    fields = [
        (0x0100, 4, 1, 2),
        (0x0101, 4, 1, 2),
        (0x0102, 3, 1, 8),
        (0x0103, 3, 1, 1),
        (0x0106, 3, 1, 32803),
        (0x0111, 4, 1, 0),
        (0x0115, 3, 1, 1),
        (0x0116, 4, 1, 2),
        (0x0117, 4, 1, 4),
        (0x828D, 3, 2, 0x00020002),
        (0x828E, 1, 4, 0x02010100),
        (0x8769, 4, 1, 0),
        (0xC612, 1, 4, 0x0401),
    ]
    exif_offset = 8 + 2 + 12 * len(fields) + 4
    strip = exif_offset + 2 + 12 + 4
    offsets = {0x0111: strip, 0x8769: exif_offset}
    target = b"II*\0" + struct.pack("<IH", 8, len(fields))
    for tag, kind, count, value in fields:
        target += struct.pack("<HHII", tag, kind, count, offsets.get(tag, value))
    target += struct.pack("<IHHHI4sI", 0, 1, 0xA434, 2, 4, b"RAW\0", 0)
    assert len(target) == strip
    pixels = bytes([17, 39, 51, 118])
    target += pixels
    assert native_values(om.read_bytes(target))[0xA434] == b"RAW"
    projection = om.TransferProjectionOptions()
    projection.xmp_portable_profile = om.XmpPortableProfile.Standard
    projection.xmp_preferred_prefixes = {URI: "studio"}
    document = translated(camera())
    for step in range(2):
        output = transfer(
            directory,
            document,
            target,
            om.TransferTargetFormat.Dng,
            projection,
            f"raw{step}.dng",
            dng_target_mode=om.DngTargetMode.ExistingTarget,
        )
        native = native_values(om.read_bytes(output))
        assert native[0xA434] == b"RAW" and 0xA433 not in native
        assert native[0x9206] == (7, 2)
        assert native[0x9292] == b"0410" and native[0x9012] == b"+05:30"
        assert output[strip : strip + 4] == pixels
        assert b"<exifEX:LensModel>Studio 35</exifEX:LensModel>" in output
        assert b"<studio:Samples>256</studio:Samples>" in output
        if step:
            assert output == target
        target = output


OTHER_URI = "urn:other"
RDF = "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
REF = "http://ns.adobe.com/xap/1.0/sType/ResourceRef#"
MM = "http://ns.adobe.com/xap/1.0/mm/"
MFS = "http://ns.adobe.com/xap/1.0/sType/ManifestItem#"


def jpeg_with_xmp(packet):
    body = b"http://ns.adobe.com/xap/1.0/\0" + packet
    return b"\xff\xd8\xff\xe1" + struct.pack(">H", len(body) + 2) + body + b"\xff\xd9"


def test_flat_namespaces():
    def fields(doc):
        return [(e.xmp_schema_ns, e.xmp_path) for e in doc if e.value() == b"retained"]

    cases = [
        (
            '<s:Group rdf:parseType="Resource">'
            "<ref:documentID>retained</ref:documentID></s:Group>"
        ),
        '<s:Group rdf:parseType="Resource"><b:Detail>retained</b:Detail></s:Group>',
        (
            '<s:Group rdf:parseType="Resource"><s:Values><rdf:Seq>'
            "<rdf:li>retained</rdf:li></rdf:Seq></s:Values></s:Group>"
        ),
        (
            '<s:Group><rdf:Seq><rdf:li rdf:parseType="Resource"><s:Names>'
            '<rdf:Alt><rdf:li xml:lang="de">retained</rdf:li></rdf:Alt>'
            "</s:Names></rdf:li></rdf:Seq></s:Group>"
        ),
        (
            '<mm:Manifest><rdf:Bag><rdf:li rdf:parseType="Resource">'
            '<m:reference rdf:parseType="Resource"><ref:filePath rdf:parseType="Resource">'
            "<mm:Detail>retained</mm:Detail></ref:filePath></m:reference>"
            "</rdf:li></rdf:Bag></mm:Manifest>"
        ),
        (
            '<s:Group><rdf:Seq><rdf:li rdf:parseType="Resource">'
            '<s:Child rdf:parseType="Resource"><ref:Leaf rdf:parseType="Resource">'
            "<b:Detail>retained</b:Detail></ref:Leaf></s:Child></rdf:li></rdf:Seq></s:Group>"
        ),
        '<s:Group rdf:parseType="Resource"><d:Data>retained</d:Data></s:Group>',
        '<mm:Group rdf:parseType="Resource"><e:Data>retained</e:Data></mm:Group>',
    ]
    for body in cases:
        packet = (
            f'<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="{RDF}" '
            f'xmlns:s="{URI}" xmlns:b="{OTHER_URI}" xmlns:ref="{REF}" '
            f'xmlns:mm="{MM}" xmlns:m="{MFS}" xmlns:e="http://cipa.jp/exif/1.0/" '
            'xmlns:d="http://ns.adobe.com/dng/1.0/"><rdf:Description rdf:about="">'
            f"{body}</rdf:Description></rdf:RDF></x:xmpmeta>"
        ).encode()
        original = om.read_bytes(jpeg_with_xmp(packet))
        expect = fields(original)
        assert len(expect) == 1
        data, res = original.dump_xmp_portable(
            include_existing_xmp=True,
            existing_namespace_policy=CUSTOM,
            preferred_prefixes={URI: "studio", OTHER_URI: "other"},
        )
        assert res.status == om.XmpDumpStatus.Ok
        ET.fromstring(data)
        assert data.count(b"retained") == 1 and b"stRef:stRef:" not in data
        assert fields(om.read_bytes(jpeg_with_xmp(data))) == expect
        if "<b:Detail>" in body:
            assert b"<other:Detail>" in data
        if "<e:Data>" in body:
            standard, stats = original.dump_xmp_portable(include_existing_xmp=True)
            assert stats.status == om.XmpDumpStatus.Ok
            assert b"<exifEX:Data>" in standard
            ET.fromstring(standard)


if __name__ == "__main__":
    test_thermal_privacy()
    test_chunk_privacy_decisions()
    test_projected_time_writeback()
    test_logical_fields()
    test_print_resolution_translation()
    test_prefixes()
    if "expat" in om.info_lines()[0]:
        test_flat_namespaces()
    with tempfile.TemporaryDirectory() as folder:
        test_transfer(Path(folder))
        test_backing_dng_identity(Path(folder))
    print("Logical authoring, custom namespaces and repeat edits passed")
