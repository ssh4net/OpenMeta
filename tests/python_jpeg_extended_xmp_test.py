# SPDX-License-Identifier: Apache-2.0
"""Verify the public JPEG edit API against physical APP1 bytes and parsed XML."""

import hashlib
import runpy
import struct
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

import openmeta as om

MAIN = b"http://ns.adobe.com/xap/1.0/\0"
EXT = b"http://ns.adobe.com/xmp/extension/\0"
NOTE = "{http://ns.adobe.com/xmp/note/}HasExtendedXMP"
URI = "urn:studio:render"
TAG = "{" + URI + "}"
CUSTOM = om.XmpExistingNamespacePolicy.PreserveCustom
DECODE = {"preserve_custom_xmp_structures": True}
OPTIONS = {"xmp_include_existing": True, "xmp_existing_namespace_policy": CUSTOM}
JPEG = bytes.fromhex(
    "ffd8 fffe 0006 6b656570 "
    "ffc0 0011 08 0002 0003 03 01 2200 02 1101 03 1101 "
    "ffda 000c 03 0100 0211 0311 00 3f00 12 ff00 34 ffd9"
)
VALUE = "original private detail " + "αΩ<&>" * 19001
HAS_EXPAT = "expat" in om.info_lines()[0]


def attributes(**properties):
    return om.create_metadata_store(
        [
            om.metadata_typed_entry(
                om.metadata_typed_xmp_key(URI, name), om.metadata_typed_text(value)
            )
            for name, value in properties.items()
        ]
    )


def settings(limit):
    projection = om.TransferProjectionOptions()
    assert projection.jpeg_extended_xmp_max_bytes == 0
    projection.jpeg_extended_xmp_max_bytes = limit
    projection.xmp_preferred_prefixes = {URI: "studio"}
    return projection


def edit(snapshot, target, limit=0, **options):
    result = om.unsafe_transfer_snapshot_probe(
        snapshot,
        target_format=om.TransferTargetFormat.Jpeg,
        target_bytes=target,
        include_edited_bytes=True,
        projection=settings(limit),
        **OPTIONS,
        **options,
    )
    assert result["overall_status"] == om.TransferStatus.Ok, result["overall_status"]
    return result["edited_bytes"]


def app1(payload):
    return b"\xff\xe1" + struct.pack(">H", len(payload) + 2) + payload


def custom_structure_packet(studio_value=b"studio item", other_value=b"other item"):
    return (
        b"""<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>
<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"
 xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"
 xmlns:studio=\"urn:studio:render\" xmlns:other=\"urn:studio:other\">
 <rdf:RDF><rdf:Description>
  <studio:Record rdf:parseType=\"Resource\">
   <studio:Items><rdf:Bag><rdf:li>"""
        + studio_value
        + b"""</rdf:li></rdf:Bag></studio:Items>
  </studio:Record>
  <other:Record rdf:parseType=\"Resource\">
   <other:Items><rdf:Seq><rdf:li>"""
        + other_value
        + b"""</rdf:li></rdf:Seq></other:Items>
  </other:Record>
 </rdf:Description></rdf:RDF>
</x:xmpmeta><?xpacket end=\"w\"?>"""
    )


def inspect_markers(data, original=JPEG):
    pos = 2
    main = []
    chunks = []
    rest = data[:2]
    while data[pos : pos + 2] not in (b"\xff\xda", b"\xff\xd9"):
        assert data[pos] == 255 and len(data) >= pos + 4
        length = int.from_bytes(data[pos + 2 : pos + 4], "big")
        end = pos + 2 + length
        assert length >= 2 and end <= len(data)
        payload = data[pos + 4 : end]
        if data[pos + 1] == 225 and payload.startswith(MAIN):
            main.append(payload[len(MAIN) :])
        elif data[pos + 1] == 225 and payload.startswith(EXT):
            chunks.append(payload)
        else:
            rest += data[pos:end]
        pos = end
    assert rest + data[pos:] == original
    return main, chunks


def unpack(data, expected):
    (main,), chunks = inspect_markers(data)
    assert len(chunks) >= 2 and len(main) <= 65502
    assert main.startswith(b"<?xpacket ") and b'<?xpacket end="w"?>' in main
    root = ET.fromstring(main)
    assert root.findtext(".//" + TAG + "Samples") == "256"
    assert root.find(".//" + TAG + "Detail") is None
    (link,) = root.findall(".//" + NOTE)
    guid = link.text.encode("ascii")
    full = reassemble(guid, chunks)
    assert b"<?xpacket" not in full and b"<?xml " not in full
    extension = ET.fromstring(full)
    assert extension.findtext(".//" + TAG + "Detail") == expected
    assert extension.find(".//" + TAG + "Samples") is None
    assert extension.find(".//" + NOTE) is None
    return main, chunks


def reassemble(guid, chunks):
    assert len(guid) == 32
    full = bytearray()
    sizes = set()
    for index, chunk in enumerate(chunks):
        assert chunk[35:67] == guid
        length, offset = struct.unpack(">II", chunk[67:75])
        assert offset == len(full)
        assert 75 < len(chunk) <= 65533
        if index + 1 < len(chunks):
            assert len(chunk) == 65533
        sizes.add(length)
        full.extend(chunk[75:])
    assert sizes == {len(full)}
    assert hashlib.md5(full, usedforsecurity=False).hexdigest().upper().encode() == guid
    return bytes(full)


def values(doc, field):
    return [
        e.value(max_bytes=1 << 20)
        for e in doc
        if e.xmp_schema_ns == URI and e.xmp_path == field
    ]


def check_read(data, expected):
    doc = om.read_bytes(data)
    assert doc.xmp_status == om.XmpDecodeStatus.Ok
    assert values(doc, "Detail") == [expected.encode()]
    assert values(doc, "Samples") == [b"256"]
    assert not any(e.xmp_path == "HasExtendedXMP" for e in doc)
    assert sum(e.xmp_path == "XMPToolkit" for e in doc) == 1


def check_named_overflow():
    # Both compact properties and link use noncanonical prefixes. Only
    # the indexed link value may change when the standard packet fills.
    rdf = "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
    start = f"<r:RDF xmlns:r='{rdf}'><r:Description xmlns:q7='{URI}' "
    extension = (start + "q7:Retained='one > zero'/></r:RDF>").encode()
    guid = hashlib.md5(extension, usedforsecurity=False).hexdigest().upper()
    main = (
        start + "q7:Compact='keep' xmlns:note='http://ns.adobe.com/xmp/note/' "
        f"note:HasExtendedXMP='{guid}'/></r:RDF>"
    ).encode()
    payload = EXT + guid.encode() + struct.pack(">II", len(extension), 0) + extension
    source = JPEG[:2] + app1(MAIN + main) + app1(payload) + JPEG[2:]
    schema = {"xmp_namespaces": {URI: "lab"}, "xmp_fields": {"XMP-lab:Large": "text"}}
    changes = [("XMP-lab:Large", "A" * 70000)]
    image, counts = om.create_missing_metadata(source, changes, **schema)
    assert counts["created"] == 1
    assert om.create_missing_metadata(image, changes, **schema)[0] == image
    for mode, value in [("create", changes[0][1]), ("replace", "edited"), ("remove", "")]:
        if mode != "create":
            image, _ = om.edit_named_metadata(image, [("XMP-lab:Large", value)], mode=mode, **schema)
        (standard,), chunks = inspect_markers(image)
        desc = ET.fromstring(standard).find(f"{{{rdf}}}Description")
        current = desc.attrib[NOTE].encode()
        assert standard == main.replace(guid.encode(), current)
        full = reassemble(current, chunks)
        if mode == "create":
            assert len(chunks) == 2 and current != guid.encode()
        assert [item.text for item in ET.fromstring(full).iter(TAG + "Large")] == (
            [value] if value else []
        )
        doc = om.read_bytes(image, **DECODE)
        assert doc.xmp_read_complete
        assert values(doc, "Retained") == [b"one > zero"]
        assert values(doc, "Compact") == [b"keep"]
        assert values(doc, "Large") == ([value.encode()] if value else [])
    assert full == extension

    check_named_list(start, main, guid)


def check_named_list(start, main, guid):
    # A compact standard attribute and a list inside the extension can
    # change together. The index must keep the two namespace scopes apart.
    rdf = "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
    sequence = (
        start + "xmlns:dc='http://purl.org/dc/elements/1.1/'>"
        "<dc:subject><r:Bag><r:li>one</r:li></r:Bag></dc:subject>"
        "</r:Description></r:RDF>"
    ).encode()
    new_id = hashlib.md5(sequence, usedforsecurity=False).hexdigest().upper().encode()
    standard = main.replace(guid.encode(), new_id)
    group = EXT + new_id + struct.pack(">II", len(sequence), 0) + sequence
    original = JPEG[:2] + app1(MAIN + standard) + app1(group) + JPEG[2:]
    schema = {"xmp_namespaces": {URI: "lab"}, "xmp_fields": {"XMP-lab:Compact": "text"}}
    changed, _ = om.edit_named_metadata(
        original, [("XMP-lab:Compact", "next"), ("XMP-dc:Subject", "two")],
        mode="replace", **schema,
    )
    appended, _ = om.edit_named_metadata(
        changed, [("XMP-dc:Subject", "three")], mode="append"
    )
    (standard,), chunks = inspect_markers(appended)
    tree = ET.fromstring(standard)
    assert [node.text for node in tree.iter(TAG + "Compact")] == ["next"]
    (current,) = [node.attrib[NOTE].encode() for node in tree.iter() if NOTE in node.attrib]
    bag = ET.fromstring(reassemble(current, chunks)).find(f".//{{{rdf}}}Bag")
    assert [item.text for item in bag] == ["two", "three"]


def check_unselected_image_claims():
    # This is metadata on the original image, with no corresponding
    # video in the fixture. It must survive without becoming editable.
    camera = "http://ns.google.com/photos/1.0/camera/"
    prefix = (
        b"<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
        b"<r:Description xmlns:c='http://ns.google.com/photos/1.0/camera/' "
        b"c:MicroVideoOffset='998'><!--keep--></r:Description>"
    )
    suffix = b"</r:RDF>"

    def source(packet):
        return JPEG[:2] + app1(MAIN + packet) + JPEG[2:]

    original = source(prefix + suffix)
    field = "XMP-dc:Subject"
    updated, _ = om.create_missing_metadata(original, [(field, "one")])
    updated, _ = om.edit_named_metadata(updated, [(field, "two")], mode="append")
    (standard,), chunks = inspect_markers(updated)
    assert standard.startswith(prefix) and standard.endswith(suffix) and not chunks
    items = ET.fromstring(standard).findall(".//{http://www.w3.org/1999/02/22-rdf-syntax-ns#}li")
    assert [li.text for li in items] == ["one", "two"]
    restored, _ = om.edit_named_metadata(updated, [(field, "")], mode="remove")
    assert inspect_markers(restored) == ([prefix + suffix], [])

    alias = "XMP-action:MicroVideo"
    options = {"xmp_namespaces": {camera: "action"}, "xmp_fields": {alias: "text"}}
    for image, terms, kwargs in [
        (original, [(alias, "1")], options),
        (source(prefix + suffix + b"\0"), [(field, "one")], {}),
    ]:
        try:
            om.create_missing_metadata(image, terms, **kwargs)
        except ValueError as error:
            assert "unsafe_carrier" in str(error)
        else:
            raise AssertionError("an unsafe indexed update was accepted")


def check_xmp_only_edit():
    # A camera-supplied XResolution rational with a zero denominator fails
    # full-store validation. Copy only the XMP into a new edit transaction.
    exif = app1(
        b"Exif\0\0II*\0\x08\0\0\0\1\0"
        + struct.pack("<HHII", 0x011A, 5, 1, 26)
        + bytes(4)
        + struct.pack("<II", 1, 0)
    )
    data = JPEG[:2] + exif + app1(MAIN + custom_structure_packet()) + JPEG[2:]
    source = om.read_bytes(data, preserve_custom_xmp_structures=True)
    change = om.metadata_typed_set(
        om.metadata_typed_entry(
            om.metadata_typed_xmp_key(URI, "Record/Items[1]"),
            om.metadata_typed_text("modified"),
        )
    )
    try:
        source.edit_metadata_typed([change])
    except ValueError as error:
        assert "rational_denominator_zero" in str(error), str(error)
    else:
        raise AssertionError("full editing overlooked invalid EXIF")
    detached = source.xmp_only()
    assert detached.file_size == 0 and not detached.path
    # The original also carries one EXIF field and a JPEG comment.
    assert len(source) == 8
    assert len(detached) == detached.xmp_entries_decoded == 6
    assert all(e.xmp_schema_ns for e in detached)
    assert [e.xmp_container_kind for e in detached if e.xmp_path == "Record/Items"] == [
        om.XmpContainerKind.Bag, om.XmpContainerKind.Seq,
    ]
    edited = detached.edit_metadata_typed([change])
    assert values(edited, "Record/Items[1]") == [b"modified"]
    assert values(detached, "Record/Items[1]") == [b"studio item"]
    assert values(source, "Record/Items[1]") == [b"studio item"]
    output = edit(
        edited.build_transfer_source_snapshot(),
        data,
        include_exif_app1=False,
        include_iptc_app13=False,
        include_icc_app2=False,
        xmp_project_exif=False,
        xmp_project_iptc=False,
    )
    assert output.count(exif) == 1 and output.endswith(JPEG[2:])
    restored = om.read_bytes(output, preserve_custom_xmp_structures=True)
    assert values(restored, "Record/Items[1]") == [b"modified"]


def check_custom_structure_read(directory):
    packet = custom_structure_packet()
    data = JPEG[:2] + app1(MAIN + packet) + JPEG[2:]
    packet_doc = om.read_bytes(packet, **DECODE)
    assert packet_doc.xmp_read_complete
    assert values(packet_doc.xmp_only(), "Record/Items[1]") == [b"studio item"]
    flat = om.read_bytes(data)
    assert flat.xmp_status == om.XmpDecodeStatus.Ok
    assert all(e.xmp_container_kind == om.XmpContainerKind.None_ for e in flat)

    def check(document):
        assert document.xmp_status == om.XmpDecodeStatus.Ok
        kinds = {
            (e.xmp_schema_ns, e.xmp_path): e.xmp_container_kind
            for e in document if e.xmp_schema_ns in (URI, "urn:studio:other")
        }
        for ns, kind in ((URI, "Bag"), ("urn:studio:other", "Seq")):
            assert kinds[ns, "Record"] == om.XmpContainerKind.Struct
            assert kinds[ns, "Record/Items"].name == kind
            assert kinds[ns, "Record/Items[1]"] == om.XmpContainerKind.None_
        assert values(document, "Record/Items[1]") == [b"studio item"]
        assert [
            e.value() for e in document
            if e.xmp_schema_ns == "urn:studio:other" and e.xmp_path == "Record/Items[1]"
        ] == [b"other item"]

    # The decode flag follows every existing positional argument.
    check(om.read_bytes(
        data, True, False, True, False, om.C2paVerifyBackend.Auto, False, False, 0, None, True
    ))
    source = directory / "input.jpg"
    source.write_bytes(data)
    check(om.read(str(source), **DECODE))
    legacy = packet.replace(b"x:xmpmeta", b"x:xapmeta")
    assert legacy != packet
    check(om.read_bytes(legacy, **DECODE))
    check(om.read_bytes(JPEG[:2] + app1(MAIN + legacy) + JPEG[2:], **DECODE))
    side = directory / "provider.jpg"
    side.write_bytes(JPEG)
    side.with_suffix(".xmp").write_bytes(packet)
    check(om.read(str(side), include_xmp_sidecar=True, **DECODE))

    options = dict(target_format=om.TransferTargetFormat.Jpeg, **OPTIONS)
    for index, read in enumerate((
        om.read_transfer_source_snapshot_bytes(data, **DECODE),
        om.read_transfer_source_snapshot_file(str(source), **DECODE),
    )):
        assert read["xmp_status"] == om.XmpDecodeStatus.Ok
        assert read["snapshot"] is not None
        output = directory / f"snapshot-{index}.jpg"
        result = om.transfer_snapshot_file(
            read["snapshot"], edit_target_path=str(side), output_path=str(output), **options
        )
        assert result["overall_status"] == om.TransferStatus.Ok
        check(om.read(str(output), **DECODE))

    for probe, write in (
        (om.transfer_probe, om.transfer_file),
        (om.unsafe_transfer_probe, om.unsafe_transfer_file),
    ):
        args = dict(edit_target_path=str(source), **options, **DECODE)
        assert probe(str(source), **args)["overall_status"] == om.TransferStatus.Ok
        output = directory / (write.__name__ + ".jpg")
        result = write(str(source), output_path=str(output), **args)
        assert result["overall_status"] == om.TransferStatus.Ok
        check(om.read(str(output), **DECODE))

    # Existing embedded destination XMP has its own decode option path.
    output = directory / "structured-destination.jpg"
    merged = om.transfer_file(
        str(side), edit_target_path=str(source), output_path=str(output),
        xmp_existing_destination_embedded_mode=om.XmpExistingDestinationEmbeddedMode.MergeIfPresent,
        **options, **DECODE,
    )
    assert merged["overall_status"] == om.TransferStatus.Ok
    assert merged["xmp_existing_destination_embedded_loaded"]
    check(om.read(str(output), **DECODE))

    # A snapshot keeps decoded kinds. Reading another provider at execution
    # time is independent, as with a direct file transfer.
    empty = om.read_bytes(JPEG, **DECODE).xmp_only().build_transfer_source_snapshot()
    provider = dict(
        edit_target_path=str(side),
        xmp_existing_sidecar_base_path=str(side),
        xmp_existing_sidecar_mode=om.XmpExistingSidecarMode.MergeIfPresent,
        **DECODE,
        **options,
    )
    for probe in (om.transfer_snapshot_probe, om.unsafe_transfer_snapshot_probe):
        result = probe(empty, **provider)
        assert result["overall_status"] == om.TransferStatus.Ok
        assert result["xmp_existing_sidecar_loaded"]
    for write in (om.transfer_snapshot_file, om.unsafe_transfer_snapshot_file):
        dest = directory / (write.__name__ + ".jpg")
        result = write(empty, output_path=str(dest), **provider)
        assert result["overall_status"] == om.TransferStatus.Ok
        check(om.read(str(dest), **DECODE))

    malformed_packet = packet[: packet.index(b"</x:xmpmeta>")]
    malformed = JPEG[:2] + app1(MAIN + malformed_packet) + JPEG[2:]
    source.write_bytes(malformed)
    side.with_suffix(".xmp").write_bytes(malformed_packet)
    diagnostic = om.read_bytes(malformed, **DECODE)
    assert diagnostic.xmp_status == om.XmpDecodeStatus.Malformed
    side.write_bytes(data)  # A valid primary must not mask a failed sidecar.
    for incomplete in (diagnostic, om.read(str(side), include_xmp_sidecar=True, **DECODE)):
        assert not incomplete.xmp_read_complete
        assert incomplete.xmp_status != om.XmpDecodeStatus.Ok
        try:
            incomplete.xmp_only()
        except ValueError as error:
            assert "complete scan" in str(error)
        else:
            raise AssertionError("extracted XMP after an incomplete decode")
    for failed in (
        om.read_transfer_source_snapshot_bytes(malformed, **DECODE),
        om.read_transfer_source_snapshot_file(str(source), **DECODE),
    ):
        assert failed["snapshot"] is None and failed["xmp_status"] != om.XmpDecodeStatus.Ok
    output.write_bytes(b"keep")
    failed = om.transfer_file(
        str(source), edit_target_path=str(source), output_path=str(output),
        overwrite_output=True, **options, **DECODE
    )
    assert failed["overall_status"] != om.TransferStatus.Ok
    assert failed["file_status"] == om.TransferFileStatus.ReadFailed
    assert output.read_bytes() == b"keep" and not output.with_suffix(".xmp").exists()


def check_custom_extended_transfer(directory):
    source = directory / "large-input.jpg"
    source.write_bytes(JPEG)
    detail = b"exact text " + b"x" * 72000 + b" "
    source.with_suffix(".xmp").write_bytes(custom_structure_packet(studio_value=detail))
    options = dict(
        target_format=om.TransferTargetFormat.Jpeg, edit_target_path=str(source),
        xmp_existing_sidecar_base_path=str(source),
        xmp_existing_sidecar_mode=om.XmpExistingSidecarMode.MergeIfPresent,
        projection=settings(100000), **OPTIONS, **DECODE,
    )
    for mode in (om.XmpWritebackMode.EmbeddedOnly, om.XmpWritebackMode.SidecarOnly):
        output = directory / (mode.name + ".jpg")
        result = om.transfer_file(
            str(source), output_path=str(output), xmp_sidecar_base_path=str(output),
            xmp_writeback_mode=mode, **options,
        )
        assert result["overall_status"] == om.TransferStatus.Ok
        assert result["xmp_existing_sidecar_loaded"]
        sidecar = mode == om.XmpWritebackMode.SidecarOnly
        assert (EXT in output.read_bytes()) != sidecar
        assert output.with_suffix(".xmp").exists() == sidecar
        restored = om.read(str(output), include_xmp_sidecar=sidecar, **DECODE)
        assert restored.xmp_status == om.XmpDecodeStatus.Ok
        assert values(restored, "Record/Items[1]") == [detail]
        assert any(
            e.xmp_schema_ns == URI and e.xmp_path == "Record/Items"
            and e.xmp_container_kind == om.XmpContainerKind.Bag for e in restored
        )

    # A selected sidecar may be absent. A malformed packet stops the edit
    # before the existing destination or a second output can be changed.
    packet = custom_structure_packet()
    source.with_suffix(".xmp").write_bytes(packet[: packet.index(b"</x:xmpmeta>")])
    output = directory / "malformed-provider.jpg"
    output.write_bytes(b"previous image")
    result = om.transfer_file(str(source), output_path=str(output),
                              overwrite_output=True, **options)
    assert result["xmp_existing_sidecar_status"] == om.TransferStatus.Malformed
    assert not result["xmp_existing_sidecar_loaded"]
    assert result["file_status"] == om.TransferFileStatus.ReadFailed
    assert result["prepare_status"] == om.TransferStatus.Malformed
    assert result["prepare_code"] == om.PrepareTransferCode.XmpPackFailed
    assert result["overall_status"] == om.TransferStatus.Malformed
    assert output.read_bytes() == b"previous image"
    assert not output.with_suffix(".xmp").exists()


def check_subject_providers(directory):
    def packet(subject):
        return custom_structure_packet().replace(
            b"<rdf:Description>", b'<rdf:Description rdf:about="' + subject + b'">'
        )

    donor = directory / "subjects.jpg"
    output = directory / "subjects-out.jpg"
    donor.write_bytes(JPEG)
    source = om.read_bytes(packet(b"urn:first"), **DECODE).xmp_only()
    snapshot = source.build_transfer_source_snapshot()
    cfg = settings(0)
    cfg.xmp_image_data_unchanged = True
    options = dict(
        edit_target_path=str(donor), output_path=str(output), overwrite_output=True,
        projection=cfg, xmp_existing_sidecar_base_path=str(donor),
        xmp_existing_sidecar_mode=om.XmpExistingSidecarMode.MergeIfPresent,
        **OPTIONS, **DECODE,
    )
    # Property precedence cannot reconcile two different resource identities.
    donor.with_suffix(".xmp").write_bytes(packet(b"urn:second"))
    output.write_bytes(b"original")
    for precedence in (om.XmpExistingSidecarPrecedence.SidecarWins,
                       om.XmpExistingSidecarPrecedence.SourceWins):
        result = om.transfer_snapshot_file(
            snapshot, xmp_existing_sidecar_precedence=precedence, **options
        )
        assert result["xmp_existing_sidecar_loaded"]
        assert result["prepare_code"] == om.PrepareTransferCode.XmpPackFailed
        assert output.read_bytes() == b"original"
    donor.with_suffix(".xmp").write_bytes(packet(b"urn:first"))
    result = om.transfer_snapshot_file(snapshot, **options)
    assert result["overall_status"] == om.TransferStatus.Ok
    assert result["xmp_existing_sidecar_loaded"]
    assert output.read_bytes().count(b'rdf:about="urn:first"') == 1


def depth_fixture(kind):
    helpers = runpy.run_path(str(Path(__file__).with_name("cli_jpeg_extended_xmp_test.py")))
    gray_frame = helpers["gray_frame"]
    main, auxiliary = gray_frame(False), gray_frame(True)
    dd = "http://ns.google.com/photos/dd/1.0/"
    ns = {
        "rdf": "http://www.w3.org/1999/02/22-rdf-syntax-ns#",
        "rs": "http://www.metadataworkinggroup.com/schemas/regions/",
        "dim": "http://ns.adobe.com/xap/1.0/sType/Dimensions#",
        "d": dd + "device/",
        "c": dd + "container/",
        "i": dd + "item/",
        "p": dd + "profile/",
    }
    declarations = " ".join(f'xmlns:{key}="{value}"' for key, value in ns.items())
    packet = f"""<rdf:RDF {declarations}><rdf:Description rdf:about="urn:studio:raw?a=1&amp;b=2">
 <rs:Regions rdf:parseType="Resource">
  <rs:AppliedToDimensions dim:w="3" dim:h="2" dim:unit="pixel"/>
  <rs:RegionList><rdf:{kind}>
   <rdf:li rdf:parseType="Resource"><rs:Name>first</rs:Name></rdf:li>
   <rdf:li rdf:parseType="Resource"><rs:Name>second</rs:Name></rdf:li>
  </rdf:{kind}></rs:RegionList>
 </rs:Regions>
 <d:Container rdf:parseType="Resource"><c:Directory><rdf:Seq>
  <rdf:li rdf:parseType="Resource"><c:Item i:Length="0" i:Mime="image/jpeg" i:Padding="2"/></rdf:li>
  <rdf:li rdf:parseType="Resource"><c:Item i:Length="{len(auxiliary)}" i:Mime="image/jpeg"/></rdf:li>
 </rdf:Seq></c:Directory></d:Container>
 <d:Profiles><rdf:Seq><rdf:li rdf:parseType="Resource">
  <rdf:value rdf:parseType="Resource">
   <p:Type>wide</p:Type><p:CameraIndices><rdf:Seq><rdf:li>0</rdf:li></rdf:Seq></p:CameraIndices>
  </rdf:value><rdf:type>DeviceProfile</rdf:type>
 </rdf:li></rdf:Seq></d:Profiles>
</rdf:Description></rdf:RDF>""".encode()
    target = main + bytes(2) + auxiliary
    return ns, target, target[:2] + app1(MAIN + packet) + target[2:]


def check_structured_depth(directory):
    for kind in ("Bag", "Seq"):
        ns, target, data = depth_fixture(kind)
        source = om.read_bytes(data, **DECODE).xmp_only()
        # Take the exact qualified path from the reader. Two different
        # namespace URIs can use the same local name.
        (profile,) = [
            e for e in source if e.xmp_schema_ns == ns["d"] and e.xmp_path.endswith(":Type")
        ]

        def field(schema, path, value):
            return om.metadata_typed_entry(
                om.metadata_typed_xmp_key(schema, path), om.metadata_typed_text(value)
            )

        detail = "kept " + "x" * 140000
        edited = source.edit_metadata_typed([
            om.metadata_typed_set(field(ns["rs"], "Regions/RegionList[2]/Name", "edited")),
            om.metadata_typed_set(field(ns["d"], profile.xmp_path, "portrait")),
            om.metadata_typed_add(field(URI, "Detail", detail)),
        ])
        snapshot = edited.build_transfer_source_snapshot()
        cfg = settings(200000)
        cfg.xmp_image_data_unchanged = True
        options = dict(
            **OPTIONS, projection=cfg, xmp_writeback_mode=om.XmpWritebackMode.EmbeddedAndSidecar,
            xmp_sidecar_base_path=str(directory / "depth.jpg"),
        )
        result = om.unsafe_transfer_snapshot_probe(
            snapshot, target_bytes=data, include_edited_bytes=True, **options
        )
        assert result["overall_status"] == om.TransferStatus.Ok, result.get("error_message")
        output = result["edited_bytes"]
        (main,), chunks = inspect_markers(output, target)
        assert len(chunks) >= 2
        extension = b"".join(chunk[75:] for chunk in chunks)
        roots = [ET.fromstring(main), ET.fromstring(extension)]
        sidecar = ET.fromstring(result["xmp_sidecar_output"])
        subject = "urn:studio:raw?a=1&b=2"
        for root in [*roots, sidecar]:
            description = root.find("rdf:RDF/rdf:Description", ns)
            assert description is not None and description.get("{" + ns["rdf"] + "}about") == subject
            assert root.find(".//rdf:About", ns) is None
        for packets in (roots, [sidecar]):
            def texts(path):
                return [e.text for xml in packets for e in xml.findall(".//" + path, ns)]

            assert texts(f"rs:RegionList/rdf:{kind}/rdf:li/rs:Name") == ["first", "edited"]
            assert texts("d:Profiles/rdf:Seq/rdf:li/rdf:value/p:Type") == ["portrait"]
            assert texts("p:CameraIndices/rdf:Seq/rdf:li") == ["0"]
            assert texts("d:Profiles/rdf:Seq/rdf:li/rdf:type") == ["DeviceProfile"]
            assert texts("c:Directory/rdf:Seq/rdf:li/c:Item/i:Length") == [
                "0", str(len(target.split(b"\xff\xd9", 1)[1]) - 2)
            ]
            assert texts(TAG + "Detail") == [detail]
        restored = om.read_bytes(output, **DECODE)
        assert restored.xmp_read_complete
        assert values(restored, "Detail") == [detail.encode()]
        subjects = {e.value(max_bytes=128) for e in restored
                    if e.xmp_schema_ns == ns["rdf"] and e.xmp_path == "About"}
        assert subjects == {subject.encode()}
        # A second dump of the linked packets must coalesce equal subjects.
        again, _ = restored.xmp_only().dump_xmp_portable(
            include_existing_xmp=True, existing_namespace_policy=CUSTOM
        )
        assert ET.fromstring(again).find("rdf:RDF/rdf:Description", ns).get(
            "{" + ns["rdf"] + "}about"
        ) == subject
        assert any(
            e.xmp_schema_ns == ns["rs"] and e.xmp_path == "Regions/RegionList"
            and e.xmp_container_kind.name == kind for e in restored
        )

        if kind == "Bag":
            for same_image in (False, True):
                cfg.xmp_image_data_unchanged = same_image
                cfg.omit_personal = same_image
                redacted = om.unsafe_transfer_snapshot_probe(
                    snapshot, target_bytes=data, include_edited_bytes=True, **options
                )
                assert redacted["overall_status"] == om.TransferStatus.Ok
                for medium in ("edited_bytes", "xmp_sidecar_output"):
                    packet = om.read_bytes(redacted[medium], **DECODE)
                    assert packet.xmp_read_complete and values(packet, "Detail") == [detail.encode()]
                    assert not any(e.xmp_schema_ns == ns["rdf"] and e.xmp_path == "About"
                                   for e in packet)
                    assert not any(e.xmp_schema_ns == ns["rs"] for e in packet)
                    assert any(e.xmp_schema_ns == ns["d"] for e in packet) == same_image
                if not same_image:
                    assert redacted["prepare_property_report"]["target_image"] > 0
            cfg.omit_personal = False

        # The same operation on a truncated target must publish neither output.
        bad = directory / "short.jpg"
        bad.write_bytes(data[:-1])
        dest = directory / "depth.jpg"
        side = dest.with_suffix(".xmp")
        dest.write_bytes(b"old image")
        side.write_bytes(b"old sidecar")
        failed = om.transfer_snapshot_file(
            snapshot, edit_target_path=str(bad), output_path=str(dest),
            overwrite_output=True, overwrite_xmp_sidecar=True, **options,
        )
        assert failed["overall_status"] != om.TransferStatus.Ok
        assert "missing JPEG auxiliary" in failed["prepare_message"]
        assert dest.read_bytes() == b"old image" and side.read_bytes() == b"old sidecar"
        assert bad.read_bytes() == data[:-1]


def check_damage(main, chunks):
    wrong = bytearray(chunks[-1])
    wrong[-10] ^= 1
    bad_length = bytearray(chunks[-1])
    bad_length[70] ^= 1
    overlap = bytearray(chunks[1])
    overlap[71:75] = (1).to_bytes(4, "big")
    for invalid in (
        [],
        chunks[:-1],
        [*chunks, chunks[0]],
        [*chunks[:-1], wrong],
        [*chunks, bad_length],
        [chunks[0], overlap, *chunks[2:]],
    ):
        broken = JPEG[:2] + app1(MAIN + main) + b"".join(map(app1, invalid)) + JPEG[2:]
        doc = om.read_bytes(broken)
        assert doc.xmp_status == om.XmpDecodeStatus.Malformed
        assert values(doc, "Samples") == [b"256"] and not values(doc, "Detail")


def check_transfer(directory):
    document = attributes(Samples="256", Detail=VALUE)
    snapshot = document.build_transfer_source_snapshot()
    packet, _ = document.dump_xmp_portable(
        include_existing_xmp=True,
        existing_namespace_policy=CUSTOM,
        preferred_prefixes={URI: "studio"},
    )
    limit = len(packet)
    assert limit > 262144
    target = directory / "input.jpg"
    target.write_bytes(JPEG)
    output = directory / "output.jpg"
    for cap in (0, limit - 1, 67108865):
        result = om.transfer_snapshot_file(
            snapshot,
            target_format=om.TransferTargetFormat.Jpeg,
            edit_target_path=str(target),
            output_path=str(output),
            projection=settings(cap),
            xmp_writeback_mode=om.XmpWritebackMode.EmbeddedAndSidecar,
            **OPTIONS,
        )
        assert result["overall_status"] != om.TransferStatus.Ok
        assert target.read_bytes() == JPEG and not output.exists()
        assert not list(directory.glob("*.xmp"))

    result = om.transfer_snapshot_file(
        snapshot,
        target_format=om.TransferTargetFormat.Jpeg,
        edit_target_path=str(target),
        output_path=str(output),
        projection=settings(limit),
        xmp_writeback_mode=om.XmpWritebackMode.EmbeddedAndSidecar,
        **OPTIONS,
    )
    assert result["overall_status"] == om.TransferStatus.Ok, result["overall_status"]
    first = output.read_bytes()
    assert target.read_bytes() == JPEG
    assert first == edit(snapshot, JPEG, limit)
    assert first == edit(snapshot, first, limit)
    (sidecar,) = directory.glob("*.xmp")
    assert sidecar.read_bytes() == packet and b"HasExtendedXMP" not in packet
    main, chunks = unpack(first, VALUE)
    if HAS_EXPAT:
        check_read(first, VALUE)
        assert values(om.read(str(output)), "Detail") == [VALUE.encode()]
        shuffled = (
            JPEG[:2]
            + b"".join(map(app1, reversed(chunks)))
            + app1(MAIN + main)
            + JPEG[2:]
        )
        check_read(shuffled, VALUE)
        check_damage(main, chunks)

        merged = directory / "merged.jpg"
        updated = attributes(Updated="today").build_transfer_source_snapshot()
        result = om.transfer_snapshot_file(
            updated,
            target_format=om.TransferTargetFormat.Jpeg,
            edit_target_path=str(output),
            output_path=str(merged),
            projection=settings(limit + 1024),
            xmp_existing_destination_embedded_mode=(
                om.XmpExistingDestinationEmbeddedMode.MergeIfPresent
            ),
            **OPTIONS,
        )
        assert result["overall_status"] == om.TransferStatus.Ok
        assert result["xmp_existing_destination_embedded_loaded"]
        check_read(merged.read_bytes(), VALUE)
        assert values(om.read(str(merged)), "Updated") == [b"today"]

    empty = om.create_metadata([]).build_transfer_source_snapshot()
    assert edit(empty, first) == first
    small = attributes(Detail="new").build_transfer_source_snapshot()
    replaced = edit(small, first)
    assert replaced == edit(small, JPEG)
    assert b"original private detail" not in replaced and EXT not in replaced
    assert b"<studio:Detail>new</studio:Detail>" in replaced
    stripped = directory / "clean.jpg"
    saved = om.transfer_snapshot_file(
        small,
        target_format=om.TransferTargetFormat.Jpeg,
        edit_target_path=str(output),
        output_path=str(stripped),
        projection=settings(0),
        xmp_writeback_mode=om.XmpWritebackMode.SidecarOnly,
        xmp_destination_embedded_mode=om.XmpDestinationEmbeddedMode.StripExisting,
        **OPTIONS,
    )
    assert saved["overall_status"] == om.TransferStatus.Ok
    assert stripped.read_bytes() == JPEG and output.read_bytes() == first
    assert (
        b"<studio:Detail>new</studio:Detail>"
        in Path(saved["xmp_sidecar_path"]).read_bytes()
    )
    assert sidecar.read_bytes() == packet


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("The JPEG regression checks require assertions")
    with tempfile.TemporaryDirectory() as folder:
        check_transfer(Path(folder))
        blank = om.read_bytes(JPEG, **DECODE)
        assert blank.xmp_read_complete and len(blank.xmp_only()) == 0
        if not HAS_EXPAT:
            unsupported = JPEG[:2] + app1(MAIN + custom_structure_packet()) + JPEG[2:]
            for opts in (DECODE, {}):
                assert not om.read_bytes(unsupported, **opts).xmp_read_complete
        if HAS_EXPAT:
            check_unselected_image_claims()
            check_named_overflow()
            check_xmp_only_edit()
            check_structured_depth(Path(folder))
            check_subject_providers(Path(folder))
            check_custom_structure_read(Path(folder))
            check_custom_extended_transfer(Path(folder))
    print(
        "JPEG Extended XMP serialization, limits and editing passed. Decode enabled",
        HAS_EXPAT,
    )
