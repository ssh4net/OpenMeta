#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check named metadata creation, discovery, and Python input bounds."""

from pathlib import Path
import runpy
import struct
import xml.etree.ElementTree as ET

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


def _test_custom_named_xmp():
    namespace_uri = "urn:openmeta:test:named:1"
    namespaces = {namespace_uri: "lab"}
    declarations = {
        "XMP-lab:Record": "struct",
        "XMP-lab:Record/Session": "struct",
        "XMP-lab:Record/Session/Crew": "seq",
        "XMP-lab:Record/Session/Crew[]/Name": "text",
        "XMP-lab:Record/Session/Crew[]/Role": "text",
        "XMP-lab:Record/Keywords": "bag",
        "XMP-lab:Record/Labels": "lang_alt",
    }
    fields = [
        ("XMP-lab:Record/Session/Crew[2]/Name", "Mika"),
        ("XMP-lab:Record/Session/Crew[2]/Role", "editor"),
        ("XMP-lab:Record/Session/Crew[1]/Name", "Ari"),
        ("XMP-lab:Record/Session/Crew[1]/Role", "author"),
        ("XMP-lab:Record/Keywords", "amber"),
        ("XMP-lab:Record/Keywords", "blue"),
        ("XMP-lab:Record/Keywords", "amber"),
        ("XMP-lab:Record/Labels-x-default", "Night walk"),
        ("XMP-lab:Record/Labels-fr", "Balade du soir"),
    ]

    def check_document(document):
        entries = [
            entry for entry in _entry_values(document)
            if entry.xmp_schema_ns == namespace_uri
        ]
        kinds = {
            entry.xmp_path: entry.xmp_container_kind
            for entry in entries
            if entry.xmp_container_kind != openmeta.XmpContainerKind.None_
        }
        expected_kinds = {
            "Record": openmeta.XmpContainerKind.Struct,
            "Record/Session": openmeta.XmpContainerKind.Struct,
            "Record/Session/Crew": openmeta.XmpContainerKind.Seq,
            "Record/Keywords": openmeta.XmpContainerKind.Bag,
            "Record/Labels": openmeta.XmpContainerKind.LangAlt,
        }
        assert {path: kinds[path] for path in expected_kinds} == expected_kinds

        values = {entry.xmp_path: _text(entry) for entry in entries}
        assert values["Record/Session/Crew[1]/Name"] == "Ari"
        assert values["Record/Session/Crew[1]/Role"] == "author"
        assert values["Record/Session/Crew[2]/Name"] == "Mika"
        assert values["Record/Session/Crew[2]/Role"] == "editor"
        bag_values = [
            _text(entry) for entry in entries
            if entry.xmp_path.startswith("Record/Keywords[")
        ]
        assert sorted(bag_values) == ["amber", "amber", "blue"]
        assert values["Record/Labels[@xml:lang=x-default]"] == "Night walk"
        assert values["Record/Labels[@xml:lang=fr]"] == "Balade du soir"

    document = openmeta.create_named_metadata(
        fields, xmp_namespaces=namespaces, xmp_fields=declarations
    )
    check_document(document)

    if openmeta.build_info()["has_expat"]:
        source = _jpeg_1x1()
        created, report = openmeta.create_missing_metadata(
            source, fields, xmp_namespaces=namespaces, xmp_fields=declarations
        )
        assert created != source and source == _jpeg_1x1()
        assert report["created"] > 0
        assert report["preserved"] == 0 and report["rejected"] == 0
        packet, _ = document.dump_xmp_portable(
            include_exif=False,
            include_existing_xmp=True,
            include_iptc=False,
            existing_namespace_policy=openmeta.XmpExistingNamespacePolicy.PreserveCustom,
        )
        assert packet
        check_document(
            openmeta.read_bytes(packet, preserve_custom_xmp_structures=True)
        )
        check_document(
            openmeta.read_bytes(created, preserve_custom_xmp_structures=True)
        )
        schema = dict(xmp_namespaces=namespaces, xmp_fields=declarations)
        _expect_status(
            openmeta.edit_named_metadata, "incompatible_metadata", 0, created,
            [("XMP-lab:Record/Session/Crew[1]/Name", "Kai")],
            mode="replace", **schema,
        )
        cleared, counts = openmeta.edit_named_metadata(
            created, [("XMP-lab:Record", "")], mode="remove", **schema,
        )
        assert counts["added"] == 0 and counts["removed"] >= len(fields)
        assert cleared == source

    # Prefixes and custom declarations belong to each call. Reusing the same
    # qualified field without its schema in either API stays an unknown name.
    _expect_status(
        openmeta.create_named_metadata,
        "unknown_name", 0,
        [("XMP-lab:Record/Labels-x-default", "Night walk")],
    )
    failed_input = _jpeg_1x1()
    _expect_status(
        openmeta.create_missing_metadata,
        "unknown_name", 0,
        failed_input,
        [("XMP-lab:Record/Labels-x-default", "Night walk")],
    )
    assert failed_input == _jpeg_1x1()

    # Python dictionaries and strings are validated before native dispatch;
    # custom schemas and namespace prefixes each have independent count caps.
    for reason, invalid in (
        ("dict of URI to prefix", {"xmp_namespaces": []}),
        ("xmp_fields must be a dict", {"xmp_fields": []}),
        ("XMP namespace prefix must be a string", {"xmp_namespaces": {namespace_uri: 1}}),
        ("XMP field name must be a string", {"xmp_fields": {1: "text"}}),
        ("XMP field type", {"xmp_fields": {"XMP-lab:Bad": 1}}),
        ("expected text, struct, bag, seq or lang_alt", {"xmp_fields": {"XMP-lab:Bad": "array"}}),
        ("too many preferred XMP namespace prefixes", {
            "xmp_namespaces": {f"urn:openmeta:test:{i}": f"p{i}" for i in range(65)},
        }),
        ("too many custom XMP declarations", {
            "xmp_namespaces": namespaces,
            "xmp_fields": {f"XMP-lab:Field{i}": "text" for i in range(1025)},
        }),
    ):
        _expect_status(openmeta.create_named_metadata, reason, None, [], **invalid)

    name = "XMP-lab:Label"
    budget_fields = [(name, "é")]
    schema = {"xmp_namespaces": namespaces, "xmp_fields": {name: "text"}}
    # The field name appears once in the schema and once in the assignment.
    exact = len((namespace_uri + "lab" + name + name + "é").encode("utf-8"))
    assert openmeta.create_named_metadata(budget_fields, max_text_bytes=exact, **schema)
    if openmeta.build_info()["has_expat"]:
        created, report = openmeta.create_missing_metadata(
            _jpeg_1x1(), budget_fields, max_text_bytes=exact, **schema
        )
        assert created and report["created"] == 1
    for function, arguments in (
        (openmeta.create_named_metadata, (budget_fields,)),
        (openmeta.create_missing_metadata, (_jpeg_1x1(), budget_fields)),
    ):
        _expect_status(function, "limit_exceeded", 0, *arguments,
                       max_text_bytes=exact - 1, **schema)
        _expect_status(function, "limit_exceeded", None, *arguments,
                       max_text_bytes=len(namespace_uri), **schema)


def _native_text_and_templates():
    parse = openmeta.parse_metadata_template
    frames = openmeta.create_metadata_text_frames
    jpeg = openmeta.ContainerFormat.Jpeg
    png = openmeta.ContainerFormat.Png
    comments = parse('{"JPEG:Comment":["one","été"]}', "json")
    assert comments == (("JPEG:Comment", "one"), ("JPEG:Comment", "été"))
    assert parse(b"name,value\r\nJPEG:Comment,one\r\nJPEG:Comment,\xc3\xa9t\xc3\xa9", "csv") == comments
    wire = b"".join(_jpeg_segment(0xFE, value.encode()) for _, value in comments)
    assert frames(jpeg, comments) == wire
    original = _jpeg_1x1()
    both, counts = openmeta.create_missing_metadata(
        original, comments + (("ExifIFD:ISO", "200"),)
    )
    assert counts == {"created": 3, "preserved": 0, "rejected": 0}
    assert wire in both
    assert openmeta.read_bytes(both).find_exif("exififd", 0x8827)[0].value() == 200
    same, counts = openmeta.create_missing_metadata(both, comments, synchronize=True)
    assert same == both and counts == {"created": 0, "preserved": 2, "rejected": 0}

    fields = parse(
        'SourceFile,PNG:Title,PNG:Title-fr,PNG:Description\r\n'
        'other.png,Other,,\r\n'
        'album/photo.png,Summer,Été,"Coast, sea"\r\n',
        "csv", source_file="album/photo.png",
    )
    assert fields == (("PNG:Title", "Summer"), ("PNG:Title-fr", "Été"),
                      ("PNG:Description", "Coast, sea"))
    # Two grayscale samples. Compare the complete file including the IDAT bytes.
    source = bytes.fromhex(
        "89504e470d0a1a0a0000000d4948445200000002000000010800000000d1492056"
        "0000000b49444154789c6330df0b00012e00f5638882fc0000000049454e44ae426082"
    )
    result, counts = openmeta.create_missing_metadata(source, fields)
    assert counts == {"created": 4, "preserved": 0, "rejected": 0}
    assert result == source[:33] + frames(png, fields) + source[33:]
    for document in (openmeta.create_named_metadata(fields), openmeta.read_bytes(result)):
        assert [(e.png_text_keyword, e.png_text_field, _text(e)) for e in document] == [
            ("Title", "text", "Summer"), ("Title", "language", "fr"),
            ("Title", "text", "Été"), ("Description", "text", "Coast, sea"),
        ]
    same, counts = openmeta.create_missing_metadata(result, fields, synchronize=True)
    assert same == result and counts == {"created": 0, "preserved": 4, "rejected": 0}
    photographic = parse(b'{"ExifIFD:ISO":200,"ExifIFD:ExposureTime":"1/250"}', "json")
    assert photographic == (("ExifIFD:ISO", "200"), ("ExifIFD:ExposureTime", "1/250"))
    assert openmeta.create_named_metadata(photographic).find_exif("exififd", 0x8827)[0].value() == 200
    _expect_status(parse, "ambiguous_selection", None, '[{"a":"1"},{"a":"2"}]', "json")
    _expect_status(parse, "selection_not_found", None, '{"a":"1"}', "json", source_file="x")
    _expect_status(parse, "invalid_format", None, "a=b", "ini")
    _expect_status(parse, "invalid_utf8", None, b'{"a":"\xff"}', "json")
    _expect_status(parse, "str or bytes", None, bytearray(b"{}"), "json")
    _expect_status(frames, "limit_exceeded", 1, jpeg, comments, max_fields=1)
    _expect_status(frames, "incompatible_metadata", None, jpeg, fields)
    _expect_status(frames, "incompatible_metadata", None, png, comments)
    mixed = photographic + fields
    if openmeta.build_info()["has_expat"]:
        mixed += (("XMP-dc:Title", "A view"),)
    edited, counts = openmeta.create_missing_metadata(source, mixed)
    assert counts == {"created": len(mixed) + 1, "preserved": 0, "rejected": 0}
    assert edited.endswith(source[33:]) and frames(png, fields) in edited
    assert openmeta.read_bytes(edited).find_exif("exififd", 0x8827)[0].value() == 200
    replay, counts = openmeta.create_missing_metadata(edited, mixed)
    assert replay == edited and counts["created"] == 0
    _expect_status(openmeta.create_missing_metadata, "incompatible_metadata", None,
                   source, photographic + (("IPTC:Keywords", "sky"),))

    key = openmeta.metadata_typed_png_text_key("Café")
    comment = openmeta.metadata_typed_comment_key()
    assert (key.png_text_keyword, key.png_text_field) == ("Café", "text")
    assert comment.png_text_keyword is None and comment.kind == openmeta.MetaKeyKind.Comment
    entry = openmeta.metadata_typed_entry
    document = openmeta.create_metadata_store([
        entry(comment, openmeta.metadata_typed_text("caption")),
        entry(key, openmeta.metadata_typed_text("Paris")),
    ])
    assert _text(document[0]) == "caption"
    assert document[1].png_text_keyword == "Café" and _text(document[1]) == "Paris"
    _expect_status(openmeta.metadata_typed_png_text_key, "Latin-1", None, "x" * 80)
    _expect_status(openmeta.metadata_typed_png_text_key, "latin-1", None, "雪")


def _test_exv():
    create = openmeta.create_metadata_exv
    fields = [("Artist", "J. Lam"), ("IPTC:Keywords", "lake"),
              ("JPEG:Comment", "Print"), ("XMP-lab:Status", "Ready")]
    options = dict(preferred=True, xmp_namespaces={"urn:example:lab": "lab"},
                   xmp_fields={"XMP-lab:Status": "text"})
    data = create(fields, **options)
    assert isinstance(data, bytes) and data.startswith(b"\xff\x01Exiv2")
    assert data.endswith(b"\xff\xd9") and _jpeg_segment(0xFE, b"Print") in data
    assert b"J. Lam\0" in data and b"\x1c\x02\x19\0\x04lake" in data
    assert b"urn:example:lab" in data and b"lab:Status" in data and b"Ready" in data
    assert create(tuple(fields), **options) == data
    assert create([("JPEG:Comment", "One")]) == b"\xff\x01Exiv2\xff\xfe\0\x05One\xff\xd9"
    _expect_status(create, "limit_exceeded", None, fields, max_fields=3, **options)
    _expect_status(create, "duplicate", 4, fields + [("IFD0:Artist", "Second")], **options)
    _expect_status(create, "unknown_name", 3, fields, preferred=True)


def _test_named_editing():
    source = _jpeg_1x1()
    source_before = bytes(source)
    fields = [
        ("IFD0:Artist", "First Author"),
        ("IPTC:Keywords", "sky"),
        ("IPTC:Keywords", "blue"),
    ]
    added, counts = openmeta.edit_named_metadata(source, fields, mode="add")
    assert isinstance(added, bytes) and added != source
    assert set(counts) == {"added", "removed"}
    assert counts["added"] > 0 and counts["removed"] == 0
    assert source == source_before
    try:
        openmeta.edit_named_metadata(source, fields, "add")
    except TypeError:
        pass
    else:
        raise AssertionError("edit mode was accepted as a positional argument")
    created = openmeta.read_bytes(added)
    assert created.find_exif("ifd0", 0x013B)[0].value() == b"First Author"
    keywords = [entry for entry in _entry_values(created)
                if entry.iptc_record == 2 and entry.iptc_dataset == 25]
    assert [_text(entry) for entry in keywords] == ["sky", "blue"]

    _expect_status(
        openmeta.edit_named_metadata, "already_exists", 0, added,
        [("IFD0:Artist", "Second Author")], mode="add",
    )
    _expect_status(
        openmeta.edit_named_metadata, "missing", 0, added,
        [("IFD0:Make", "Camera")], mode="replace",
    )
    _expect_status(
        openmeta.edit_named_metadata, "unknown_name", 0, source,
        [("NotAField", "value")], mode="add",
    )
    _expect_status(
        openmeta.edit_named_metadata, "invalid_request", 0, added,
        [("IFD0:Artist", "must be empty")], mode="remove",
    )
    _expect_status(
        openmeta.edit_named_metadata, "invalid_request", None, source, fields,
        mode="Add",
    )
    _expect_status(
        openmeta.edit_named_metadata, "input must be bytes", None,
        bytearray(source), fields, mode="add",
    )
    _expect_status(
        openmeta.edit_named_metadata, "limit_exceeded", 2, source, fields,
        mode="add", max_fields=2,
    )

    replaced, counts = openmeta.edit_named_metadata(
        added,
        [("IFD0:Artist", "Second Author"), ("IPTC:Keywords", "green")],
        mode="replace",
    )
    assert counts["added"] > 0 and counts["removed"] > 0
    replacement = openmeta.read_bytes(replaced)
    assert replacement.find_exif("ifd0", 0x013B)[0].value() == b"Second Author"
    keywords = [entry for entry in _entry_values(replacement)
                if entry.iptc_record == 2 and entry.iptc_dataset == 25]
    assert [_text(entry) for entry in keywords] == ["green"]

    appended, counts = openmeta.edit_named_metadata(
        replaced, [("IPTC:Keywords", "gold")], mode="append"
    )
    assert counts["added"] > 0 and counts["removed"] == 0
    keywords = [entry for entry in _entry_values(openmeta.read_bytes(appended))
                if entry.iptc_record == 2 and entry.iptc_dataset == 25]
    assert [_text(entry) for entry in keywords] == ["green", "gold"]

    removed, counts = openmeta.edit_named_metadata(
        appended, [("IFD0:Artist", ""), ("IPTC:Keywords", "")],
        mode="remove",
    )
    assert counts["added"] == 0 and counts["removed"] > 0
    final = openmeta.read_bytes(removed)
    assert not final.find_exif("ifd0", 0x013B)
    assert not [entry for entry in _entry_values(final)
                if entry.iptc_record == 2 and entry.iptc_dataset == 25]
    assert b"Second Author" not in removed
    assert b"green" not in removed and b"gold" not in removed

    original_document = openmeta.create_named_metadata(fields)
    edited_document = original_document.edit_named_metadata(
        [("IFD0:Artist", "Document Author"), ("IPTC:Keywords", "new")],
        mode="replace",
    )
    assert isinstance(edited_document, openmeta.Document)
    assert original_document.find_exif("ifd0", 0x013B)[0].value() == b"First Author"
    assert edited_document.find_exif("ifd0", 0x013B)[0].value() == b"Document Author"
    edited_keywords = [entry for entry in _entry_values(edited_document)
                       if entry.iptc_record == 2 and entry.iptc_dataset == 25]
    assert [_text(entry) for entry in edited_keywords if not entry.is_deleted] == ["new"]
    assert sum(entry.is_deleted for entry in edited_keywords) == 2
    assert all(entry.is_dirty for entry in edited_keywords)
    assert edited_document.serialize_iptc_iim() == b"\x1c\x02\x19\x00\x03new"
    removed_document = edited_document.edit_named_metadata(
        [("IFD0:Artist", ""), ("IPTC:Keywords", "")], mode="remove"
    )
    assert not removed_document.find_exif("ifd0", 0x013B)
    assert all(entry.is_deleted for entry in _entry_values(removed_document))


def _test_psd_legacy_exif(documents):
    def original(description, date):
        # The old file uses TIFF ASCII for UTF-8 and has a short DateTime.
        tiff = (b"MM\0*\0\0\0\x08\0\x02"
                + struct.pack(">HHII", 0x010E, 2, len(description), 38)
                + struct.pack(">HHI4s", 0x0132, 2, 4, date)
                + bytes(4) + description)
        record = b"8BIM\x04\x22\003abc" + struct.pack(">I", len(tiff)) + tiff
        return documents["psd_image"](extra=record + bytes(len(tiff) % 2)), tiff

    image, source = original("Café\0".encode(), b"old\0")
    fields = [("IFD0:Copyright", "Owner")]
    if openmeta.build_info()["has_expat"]:
        fields += [("XMP-xmp:Label", "Green"), ("IPTC:Keywords", "Forest")]
    created, report = openmeta.create_missing_metadata(image, fields)
    assert report == {"created": len(fields), "preserved": 0, "rejected": 0}
    added, counts = openmeta.edit_named_metadata(image, fields, mode="add")
    assert added == created and counts == {"added": len(fields), "removed": 0}
    again, replay = openmeta.create_missing_metadata(created, fields)
    assert again == created and replay["preserved"] == len(fields)
    head, resources, _, tail = documents["psd_sections"](created)
    old_head, old_resources, _, old_tail = documents["psd_sections"](image)
    assert (head, tail, resources[0]) == (old_head, old_tail, old_resources[0])
    tiff, = (data for k, data, wire in resources if k == 0x422 and wire[6:10] == b"\003abc")
    assert tiff[:4] == source[:4] and tiff[8:len(source)] == source[8:]
    offset, = struct.unpack_from(">I", tiff, 4)
    count, = struct.unpack_from(">H", tiff, offset)
    assert count == 3
    assert tiff[offset + 2:offset + 26] == source[10:34]
    tag, kind, length, value = struct.unpack_from(">HHII", tiff, offset + 26)
    assert (tag, kind, length, tiff[value:value + length]) == (0x8298, 2, 6, b"Owner\0")
    # Re-encoding an existing field cannot use the additive path.
    _expect_status(openmeta.edit_named_metadata, "edit_failed", None, created,
                   [("IFD0:Copyright", "Other")], mode="replace")
    malformed, _ = original(b"bad\xff!\0", b"old\0")
    _expect_status(openmeta.create_missing_metadata, "edit_failed", None, malformed, fields)


def _test_indexed_jp2(documents):
    # The old packet describes a prior encoding. Only the selected roots
    # may change. A JP2 box has no JPEG APP1 size restriction.
    prefix = (
        b'<x:xmpmeta xmlns:x="adobe:ns:meta/">'
        b'<r:RDF xmlns:r="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
        b'<r:Description r:about="" xmlns:t="http://ns.adobe.com/tiff/1.0/" '
        b'xmlns:d="http://purl.org/dc/elements/1.1/" t:SamplesPerPixel="4" '
        b'd:format="image/jpeg" t:PlanarConfiguration="1">'
        b'<t:Compression>1</t:Compression><!-- untouched --></r:Description>'
    )
    suffix = b"</r:RDF></x:xmpmeta>"
    base = documents["jp2_image"]()
    uuid = documents["XMP_UUID"]
    headline = "XMP-photoshop:Headline"
    query = ".//{http://ns.adobe.com/photoshop/1.0/}Headline"

    def source(box, packet):
        body = packet if box == b"xml " else uuid + packet
        return base + struct.pack(">I4s", len(body) + 8, box) + body

    for box, pad in ((b"xml ", b""), (b"uuid", b" " * 65536)):
        original = source(box, prefix + pad + suffix)
        fields = [(headline, "Lake")]
        edited, info = openmeta.create_missing_metadata(original, fields)
        assert info["created"] == 1
        assert openmeta.create_missing_metadata(edited, fields)[0] == edited
        for mode, value in (("create", "Lake"), ("replace", "River"), ("remove", "")):
            if mode != "create":
                edited, _ = openmeta.edit_named_metadata(edited, [(headline, value)], mode=mode)
            boxes = list(documents["jp2_boxes"](edited))
            packet, = (b[16:] for k, b, _ in boxes if k == b"uuid" and b.startswith(uuid))
            assert b"".join(raw for k, b, raw in boxes
                            if k != b"uuid" or not b.startswith(uuid)) == base
            assert packet.startswith(prefix + pad) and packet.endswith(suffix)
            assert [item.text for item in ET.fromstring(packet).findall(query)] == (
                [value] if value else []
            )
        assert packet == prefix + pad + suffix

    bad = prefix.replace(b"<!-- untouched -->", b"<t:Compression>1</t:Compression>")
    _expect_status(openmeta.create_missing_metadata, "unsafe_carrier", None,
                   source(b"xml ", bad + suffix), fields)
    # The general reader supports UTF-16. The XML range writer needs UTF-8.
    wide = (prefix + suffix).decode("ascii").encode("utf-16")
    _expect_status(openmeta.create_missing_metadata, "unsafe_carrier", None,
                   source(b"uuid", wide), fields)


def _test_iim_locations_and_licensor():
    photo = runpy.run_path(str(Path(__file__).with_name("creation_photographic.py")))
    source = _jpeg_1x1()
    for second in (False, True):
        fields = photo["photographic_fields"](second)
        store = openmeta.create_named_metadata(fields)
        photo["check_iim"](store.serialize_iptc_iim(), second)
        packet, _ = store.dump_xmp_portable(
            include_exif=False, include_iptc=False, include_existing_xmp=True,
        )
        photo["check_packet"](packet, second)
        if openmeta.build_info()["has_expat"]:
            image, counts = openmeta.edit_named_metadata(
                source, fields, mode="replace" if second else "add",
            )
            assert counts["added"] > 0 and (counts["removed"] > 0) == second
            result = openmeta.read_bytes(image)
            photo["check_iim"](result.serialize_iptc_iim(), second)
            packet, _ = result.dump_xmp_portable(
                include_exif=False, include_iptc=False, include_existing_xmp=True,
            )
            photo["check_packet"](packet, second)
            source = image
    _expect_status(openmeta.create_named_metadata, "invalid_value", 1,
                   [("IPTC:DateCreated", "2024-02"), ("IPTC:TimeCreated", "010203")])
    _expect_status(openmeta.create_named_metadata, "conflict", 1,
                   [("IPTC:DateCreated", "20240101"),
                    ("XMP-photoshop:DateCreated", "2024-01-02")], synchronize=True)


def main():
    _test_iim_locations_and_licensor()
    _test_exv()
    _test_named_editing()
    capture = runpy.run_path(str(Path(__file__).with_name("creation_capture.py")))
    capture_fields = capture["capture_fields"]()
    assert openmeta.create_named_metadata(capture_fields).entry_count == 27
    for byte_order in ("<", ">"):
        original = capture["plain_tiff"](byte_order)
        updated, report = openmeta.create_missing_metadata(original, capture_fields)
        assert updated[:2] == original[:2] and report["created"] == 27
        repeat, report = openmeta.create_missing_metadata(updated, capture_fields)
        assert updated == repeat and report["preserved"] == 27
    _expect_status(openmeta.create_named_metadata, "conflict", 0,
                   [("ExifIFD:ImageTitle", "Tokyo"), ("ExifIFD:ExifVersion", "0232")])
    _expect_status(openmeta.create_named_metadata, "invalid_value", 1,
                   [("ExifIFD:ExifVersion", "0310"), ("ExifIFD:LearningOptOutIn", "0 1 0 2")])
    ext = "http://iptc.org/std/Iptc4xmpExt/2008-02-29/"
    extension = openmeta.create_named_metadata([
        ("XMP-iptcExt:Event", "Berlin"),
        ("XMP-iptcExt:Event-de", "Schau"),
        ("XMP-iptcExt:OrganisationInImageName", "Group A"),
        ("XMP-iptcExt:OrganisationInImageName", "Group B"),
        ("XMP-iptcExt:ArtworkOrObject[1]/AOCreator", "A. Lee"),
        ("XMP-iptcExt:ArtworkOrObject[1]/AOCreator", "J. Sun"),
        ("XMP-plus:Licensor[1]/LicensorName", "Agency"),
    ])
    values = {entry.xmp_path: _text(entry) for entry in _entry_values(extension)
              if entry.xmp_schema_ns == ext and entry.xmp_path.endswith("]")}
    assert values["Event[@xml:lang=de]"] == "Schau"
    assert values["OrganisationInImageName[2]"] == "Group B"
    assert values["ArtworkOrObject[1]/AOCreator[2]"] == "J. Sun"
    _expect_status(openmeta.create_named_metadata, "invalid_value", 1,
                   [("IFD0:Artist", "Lee"), ("XMP-plus:DataMining", "guess")])
    # Wheel tests run with -I and no source tree on the module search path.
    documents = runpy.run_path(str(Path(__file__).with_name("creation_documents.py")))
    _test_psd_legacy_exif(documents)
    if openmeta.build_info()["has_expat"]:
        _test_indexed_jp2(documents)
    for image in (documents["jp2_image"](), documents["psd_image"](),
                  documents["geojp2_image"](), documents["geojp2_image"](extended=True)):
        case = [("IFD0:Artist", "Owner")]
        output, counts = openmeta.create_missing_metadata(image, case)
        assert counts == {"created": 1, "preserved": 0, "rejected": 0}
        if documents["GEO_UUID"] in image:
            boxes = list(documents["jp2_boxes"](output))
            exif, = (payload[16:] for kind, payload, _ in boxes
                     if kind == b"uuid" and payload.startswith(documents["EXIF_UUID"]))
            assert b"Owner\0" in exif and b"Map\0" not in exif
            assert b"".join(box for kind, payload, box in boxes
                            if kind != b"uuid" or not payload.startswith(documents["EXIF_UUID"])) == image
            # The ordinary reader still reports both TIFF payloads.
            full = openmeta.read_bytes(output)
            entries = [full[i] for i in range(full.entry_count)]
            assert [e.geotiff_key_id for e in entries
                    if e.key_kind == openmeta.MetaKeyKind.GeotiffKey] == [1025]
            assert sorted(_text(e) for e in entries
                          if e.key_kind == openmeta.MetaKeyKind.ExifTag and e.tag == 0x013B) == ["Map", "Owner"]
            replay, counts = openmeta.create_missing_metadata(output, case)
            assert counts == {"created": 0, "preserved": 1, "rejected": 0} and replay == output
        changed = [("IFD0:Artist", "New"), ("IFD0:Copyright", "Team")]
        new, counts = openmeta.create_missing_metadata(output, changed)
        assert counts == {"created": 1, "preserved": 1, "rejected": 0}
        assert b"Owner\0" in new and b"New\0" not in new and b"Team\0" in new
        _expect_status(openmeta.create_missing_metadata, "incompatible_metadata", None,
                       output, changed, synchronize=True)
        replacement = [("IFD0:Artist", "New")]
        if openmeta.build_info()["has_expat"]:
            output, _ = openmeta.edit_named_metadata(
                output, [("XMP-dc:Title", "Sky")], mode="add"
            )
            replacement.append(("XMP-dc:Title", "Lake"))
        edited, counts = openmeta.edit_named_metadata(output, replacement, mode="replace")
        assert counts == {"added": len(replacement), "removed": len(replacement)}
        assert b"New\0" in edited and b"Owner\0" not in edited
        cleared, counts = openmeta.edit_named_metadata(
            edited, [(name, "") for name, _ in replacement], mode="remove"
        )
        assert counts == {"added": 0, "removed": len(replacement)}
        assert cleared == image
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
    assert _find_tag(tags, "JPEG:Comment")["repeatable"]
    assert _find_tag(tags, "PNG:Collection")["repeatable"]
    assert _find_tag(tags, "PNG:Title")["localized"]
    _native_text_and_templates()
    assert _find_tag(tags, "XMP-dc:Creator")["repeatable"]
    for name in ("AltTextAccessibility", "ExtDescrAccessibility"):
        assert _find_tag(tags, "XMP-iptcCore:" + name)["localized"]
    for name, kind in (("Scene", "scene_code"), ("SubjectCode", "subject_code")):
        code = _find_tag(tags, "XMP-iptcCore:" + name)
        assert code["repeatable"] and code["type"] == kind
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

    _test_custom_named_xmp()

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
