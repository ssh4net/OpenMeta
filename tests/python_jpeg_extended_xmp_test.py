# SPDX-License-Identifier: Apache-2.0
"""Verify the public JPEG edit API against physical APP1 bytes and parsed XML."""

import hashlib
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


def inspect_markers(data):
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
    assert rest + data[pos:] == JPEG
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
    assert b"<?xpacket" not in full and b"<?xml " not in full
    extension = ET.fromstring(full)
    assert extension.findtext(".//" + TAG + "Detail") == expected
    assert extension.find(".//" + TAG + "Samples") is None
    assert extension.find(".//" + NOTE) is None
    return main, chunks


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
    print(
        "JPEG Extended XMP serialization, limits and editing passed. Decode enabled",
        HAS_EXPAT,
    )
