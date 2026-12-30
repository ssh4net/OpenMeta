#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check named metadata creation, discovery, and Python input bounds."""

import struct

import openmeta


def _find_tag(tags, name):
    for tag in tags:
        if tag["name"] == name:
            return tag
    raise AssertionError(f"missing creation tag {name!r}")


def _text(entry, max_bytes=4096):
    value = entry.value(max_bytes=max_bytes)
    return value.decode("utf-8") if isinstance(value, bytes) else value


def _expect_status(function, status, field_index=None, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except (TypeError, ValueError) as error:
        message = str(error)
        assert status in message, message
        if field_index is not None:
            assert f"at field {field_index}" in message, message
    else:
        raise AssertionError(f"{function.__name__} accepted invalid input")


def _entry_values(document):
    return [document[index] for index in range(document.entry_count)]


def _jpeg_segment(marker, payload):
    return b"\xff" + bytes([marker]) + struct.pack(">H", len(payload) + 2) + payload


def _jpeg_1x1():
    app0 = b"JFIF\0\x01\x01\0\0\x01\0\x01\0\0"
    quantization = b"\0" + bytes([1] * 64)
    counts = bytes([1] + [0] * 15)
    huffman = b"\0" + counts + b"\0" + b"\x10" + counts + b"\0"
    frame = b"\x08\0\x01\0\x01\x01\x01\x11\0"
    scan = b"\x01\x01\0\0\x3f\0"
    return (
        b"\xff\xd8"
        + _jpeg_segment(0xE0, app0)
        + _jpeg_segment(0xDB, quantization)
        + _jpeg_segment(0xC4, huffman)
        + _jpeg_segment(0xC0, frame)
        + _jpeg_segment(0xDA, scan)
        + b"\x3f\xff\xd9"
    )


def main():
    tags = openmeta.metadata_creation_tags()
    assert isinstance(tags, list) and tags
    for tag in tags:
        assert set(tag) == {
            "name", "alias", "type", "repeatable", "localized", "choices"
        }
        assert isinstance(tag["name"], str)
        assert isinstance(tag["alias"], str)
        assert isinstance(tag["type"], str)
        assert isinstance(tag["repeatable"], bool)
        assert isinstance(tag["localized"], bool)
        assert isinstance(tag["choices"], list)
        assert all(
            set(choice) == {"value", "label"}
            and isinstance(choice["value"], int)
            and isinstance(choice["label"], str)
            for choice in tag["choices"]
        )

    assert _find_tag(tags, "IPTC:Keywords")["repeatable"]
    assert _find_tag(tags, "XMP-dc:Creator")["repeatable"]
    assert _find_tag(tags, "ExifIFD:WhiteBalance")["choices"]
    assert any(
        tag["localized"]
        for tag in tags
        if tag["name"].startswith("XMP-dc:Title")
        or tag["alias"].startswith("XMP-dc:Title")
    )
    assert any(
        tag["name"] == "ExifIFD:ISOSpeedRatings"
        and tag["alias"] == "ExifIFD:ISO"
        for tag in tags
    )

    document = openmeta.create_named_metadata([
        ("IFD0:Artist", "Sample Author"),
        ("ExifIFD:ISO", "200"),
        ("ExifIFD:ExposureCompensation", "-1/3"),
        ["IPTC:Keywords", "sky"],
        ("IPTC:Keywords", "dusk"),
        ("XMP-dc:Title-x-default", "Evening"),
        ("XMP-dc:Title-fr", "Soir"),
        ("XMP-dc:Creator", "Alice"),
        ["XMP-dc:Creator", "Bob"],
    ])
    assert document.path == ""
    assert document.find_exif("ifd0", 0x013B)[0].value() == b"Sample Author"
    assert document.find_exif("exififd", 0x8827)[0].value() == 200
    assert document.find_exif("exififd", 0x9204)[0].value() == (-1, 3)

    canonical_names = openmeta.create_named_metadata([
        ("ExifIFD:ISOSpeedRatings", "400"),
        ("ExifIFD:ExposureBiasValue", "1/2"),
    ])
    assert canonical_names.find_exif("exififd", 0x8827)[0].value() == 400
    assert canonical_names.find_exif("exififd", 0x9204)[0].value() == (1, 2)

    entries = _entry_values(document)
    keywords = [
        entry for entry in entries
        if entry.iptc_record == 2 and entry.iptc_dataset == 25
    ]
    assert [_text(entry) for entry in keywords] == ["sky", "dusk"]
    localized_titles = {
        entry.xmp_path: _text(entry)
        for entry in entries
        if entry.xmp_schema_ns == "http://purl.org/dc/elements/1.1/"
        and entry.xmp_path.startswith("title[")
    }
    assert localized_titles["title[@xml:lang=x-default]"] == "Evening"
    assert localized_titles["title[@xml:lang=fr]"] == "Soir"
    creators = [
        _text(entry) for entry in entries
        if entry.xmp_schema_ns == "http://purl.org/dc/elements/1.1/"
        and entry.xmp_path.startswith("creator[")
    ]
    assert creators == ["Alice", "Bob"]

    xmp_text_limit = 1024 * 1024
    exact_xmp_value = "é" * (xmp_text_limit // 2)
    exact_xmp = openmeta.create_named_metadata([
        ("XMP-dc:Description-x-default", exact_xmp_value),
    ])
    assert len(exact_xmp_value.encode("utf-8")) == xmp_text_limit
    exact_xmp_entry = exact_xmp[0]
    assert exact_xmp_entry.xmp_path == "description[@xml:lang=x-default]"
    assert _text(exact_xmp_entry, max_bytes=0) == exact_xmp_value

    preferred = openmeta.create_named_metadata(
        [("Artist", "Preferred Author")], preferred=True
    )
    assert preferred.find_exif("ifd0", 0x013B)[0].value() == b"Preferred Author"

    _expect_status(
        openmeta.create_named_metadata,
        "unknown_name", 1,
        [("IFD0:Artist", "known"), ("not a metadata field", "value")],
    )
    _expect_status(
        openmeta.create_named_metadata,
        "duplicate", 1,
        [("IFD0:Artist", "first"), ("IFD0:Artist", "second")],
    )
    _expect_status(
        openmeta.create_named_metadata,
        "invalid_value", 0,
        [("ExifIFD:ISO", "not an integer")],
    )
    _expect_status(
        openmeta.create_named_metadata,
        "out_of_range", 0,
        [("ExifIFD:ISO", "70000")],
    )
    _expect_status(
        openmeta.create_named_metadata,
        "invalid_value", 0,
        [("IFD0:Artist", 7)],
    )
    _expect_status(
        openmeta.create_named_metadata,
        "invalid_value", 0,
        [("IFD0:Artist", "Auteure é")],
    )
    _expect_status(
        openmeta.create_named_metadata,
        "invalid_value", 0,
        [("IFD0:Artist",)],
    )
    _expect_status(
        openmeta.create_named_metadata,
        "invalid_value", 0,
        iter([("IFD0:Artist", "value")]),
    )
    _expect_status(
        openmeta.create_named_metadata,
        "invalid_value", 0,
        [("IFD0:Artist", "\ud800")],
    )
    _expect_status(
        openmeta.create_named_metadata,
        "limit_exceeded", 1,
        [("IFD0:Artist", "one"), ("IFD0:Make", "two")],
        max_fields=1,
    )
    _expect_status(
        openmeta.create_named_metadata,
        "limit_exceeded", 0,
        [("X" * 257, "value")],
    )
    _expect_status(
        openmeta.create_named_metadata,
        "limit_exceeded", 0,
        [("é" * 129, "value")],
    )
    over_xmp_value = "é" * (xmp_text_limit // 2) + "x"
    assert len(over_xmp_value.encode("utf-8")) == xmp_text_limit + 1
    _expect_status(
        openmeta.create_named_metadata,
        "limit_exceeded", 0,
        [("XMP-dc:Description-x-default", over_xmp_value)],
    )
    name = "IFD0:Artist"
    _expect_status(
        openmeta.create_named_metadata,
        "limit_exceeded", 0,
        [(name, "v")],
        max_text_bytes=len(name),
    )
    _expect_status(
        openmeta.create_named_metadata,
        "invalid_options", None,
        [],
        max_fields=1025,
    )

    source = _jpeg_1x1()
    original = bytes(source)
    created, report = openmeta.create_missing_metadata(
        source,
        [("IFD0:Artist", "First Author"), ("ExifIFD:ISO", "200")],
    )
    assert isinstance(created, bytes) and created != source
    assert report == {"created": 2, "preserved": 0, "rejected": 0}
    assert source == original
    created_doc = openmeta.read_bytes(created)
    assert created_doc.find_exif("ifd0", 0x013B)[0].value() == b"First Author"
    assert created_doc.find_exif("exififd", 0x8827)[0].value() == 200

    preserved, preserve_report = openmeta.create_missing_metadata(
        created,
        [("IFD0:Artist", "Replacement Author"), ("IFD0:Make", "Example")],
    )
    assert isinstance(preserved, bytes)
    assert preserve_report == {"created": 1, "preserved": 1, "rejected": 0}
    preserved_doc = openmeta.read_bytes(preserved)
    assert preserved_doc.find_exif("ifd0", 0x013B)[0].value() == b"First Author"
    assert preserved_doc.find_exif("ifd0", 0x010F)[0].value() == b"Example"

    grouped = openmeta.create_named_metadata(
        [("IPTC:City", "Rome"), ("XMP-photoshop:Credit", "Agency"),
         ("XMP-xmp:CreateDate", "2024-01-02T00:01:02Z")],
        synchronize=True,
    )
    assert grouped.find_exif("exififd", 0x9004)[0].value() == b"2024:01:02 00:01:02"
    assert not grouped.find_exif("exififd", 0x9292)
    assert any(entry.xmp_path == "City" and _text(entry) == "Rome"
               for entry in _entry_values(grouped))
    _expect_status(openmeta.create_named_metadata, "conflict", 1,
                   [("IPTC:City", "Rome"), ("XMP-photoshop:City", "Bern")],
                   synchronize=True)
    _expect_status(openmeta.create_named_metadata, "unsupported", 0,
                   [("ExifIFD:CreateDate", "2024:01:01 12:34:56.123Z")],
                   synchronize=True)
    failure_source = _jpeg_1x1()
    failure_original = bytes(failure_source)
    _expect_status(
        openmeta.create_missing_metadata,
        "unknown_name", 0,
        failure_source,
        [("not a metadata field", "value")],
    )
    assert failure_source == failure_original


if __name__ == "__main__":
    main()
