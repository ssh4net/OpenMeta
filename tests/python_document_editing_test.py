#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check in-memory document snapshots and typed metadata editing bindings."""

import struct
import tempfile
from pathlib import Path

import openmeta


def _small_tiff():
    image = b"II*\x00" + struct.pack("<I", 8)
    image += struct.pack("<H", 1)
    image += struct.pack("<HHI", 0x010F, 2, 4) + b"OM\x00\x00"
    image += struct.pack("<I", 0)
    return image


def _expect_too_large(call):
    try:
        call()
    except RuntimeError as error:
        assert "file too large" in str(error)
    else:
        raise AssertionError("read_bytes accepted a buffer over its file limit")


def _test_typed_authoring_and_editing():
    element_type = openmeta.MetaElementType
    xmp_key = openmeta.metadata_typed_xmp_key
    entry = openmeta.metadata_typed_entry
    text = openmeta.metadata_typed_text
    integer = openmeta.metadata_typed_integer

    class ArrayValues(list):
        def __len__(self):
            return 0

    typed = openmeta.create_metadata_store(
        [
            entry(xmp_key("urn:openmeta:test", "Text"), text("alpha")),
            entry(xmp_key("urn:openmeta:test", "Count"),
                  integer(element_type.U32, 9)),
            entry(xmp_key("urn:openmeta:test", "Fractions"),
                  openmeta.metadata_typed_array(
                      element_type.URational, ArrayValues([(1, 2), (3, 4)]))),
        ]
    )
    assert typed.translation_result is None
    assert typed.entry_count == 3
    assert typed[0].value() == b"alpha"
    assert typed[1].value() == 9
    assert typed[2].value() == [(1, 2), (3, 4)]

    try:
        openmeta.create_metadata_store(
            [
                entry(xmp_key("urn:openmeta:test", "Duplicate"), text("a")),
                entry(xmp_key("urn:openmeta:test", "Duplicate"), text("b")),
            ],
            duplicate_policy=(
                openmeta.MetadataAuthoringDuplicatePolicy.RejectExactKeys
            ),
        )
    except ValueError as error:
        assert "duplicate_key" in str(error)
    else:
        raise AssertionError("duplicate typed keys were accepted")

    try:
        openmeta.create_metadata_store(
            [
                entry(
                    xmp_key("urn:openmeta:test", "InvalidRational"),
                    openmeta.metadata_typed_urational(1, 0),
                )
            ]
        )
    except ValueError as error:
        assert "validation_failed" in str(error)
    else:
        raise AssertionError("zero-denominator rational was accepted")

    exif = openmeta.create_metadata_store(
        [
            entry(
                openmeta.metadata_typed_exif_key("ifd0", 0x0112),
                integer(element_type.U16, 1),
            )
        ]
    )
    assert exif.find_exif("ifd0", 0x0112)[0].value() == 1

    dates = openmeta.create_metadata(
        [
            openmeta.metadata_creation_text(
                openmeta.MetadataCreationFieldKind.CreateDate,
                "2026-12-25T01:02:03Z",
            )
        ]
    )
    translated_dates = dates.translate_creation_dates(
        date_created_to_iptc_created=False
    )
    assert translated_dates.translation_result["family"] == "creation_dates"
    assert translated_dates.translation_result["source_properties"] > 0

    value_key = xmp_key("urn:openmeta:test", "Editable")
    source = openmeta.create_metadata_store(
        [entry(value_key, integer(element_type.U32, 7))]
    )
    changed = source.edit_metadata_typed(
        [
            openmeta.metadata_typed_set(
                entry(value_key, integer(element_type.U32, 11)), occurrence=0
            )
        ]
    )
    assert source[0].value() == 7
    assert changed[0].value() == 11
    assert source.translation_result is None
    assert changed.translation_result is None
    removed = source.edit_metadata_typed(
        [openmeta.metadata_typed_remove_all(value_key)]
    )
    removed_packet, _ = removed.dump_xmp_portable(
        include_exif=False, include_iptc=False, include_existing_xmp=True
    )
    assert b"Editable" not in removed_packet

    try:
        source.edit_metadata_typed(
            [
                openmeta.metadata_typed_set(
                    entry(value_key, integer(element_type.U32, 13)),
                    occurrence=0,
                ),
                openmeta.metadata_typed_add(
                    entry(value_key, integer(element_type.U32, 17))
                ),
            ]
        )
    except ValueError as error:
        assert "at operation 1" in str(error)
    else:
        raise AssertionError("late duplicate typed edit was accepted")
    assert source[0].value() == 7

    try:
        integer(element_type.U8, 256)
    except (ValueError, OverflowError):
        pass
    else:
        raise AssertionError("out-of-range integer factory input was accepted")

    try:
        openmeta.metadata_typed_array(element_type.URational, [(1, 2, 3)])
    except ValueError:
        pass
    else:
        raise AssertionError("incorrect rational array shape was accepted")

    gps = openmeta.create_metadata_store(
        [
            entry(
                xmp_key("http://ns.adobe.com/exif/1.0/", "GPSLatitude"),
                text("35,48.125N"),
            )
        ]
    )
    dirty_only = gps.translate_gps_metadata(
        longitude_to_exif=False, altitude_to_exif=False
    )
    assert dirty_only.translation_result["family"] == "gps"
    assert dirty_only.translation_result["groups_translated"] == 1
    assert dirty_only.translation_result["entries_added"] == 3

    if not openmeta.build_info()["has_expat"]:
        return

    with tempfile.TemporaryDirectory() as temp_dir:
        path = Path(temp_dir) / "clean-gps.tif"
        path.write_bytes(_small_tiff())
        path.with_suffix(".xmp").write_text(
            "<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
            "<r:Description xmlns:e='http://ns.adobe.com/exif/1.0/' "
            "e:GPSLatitude='35,48.125N'/></r:RDF>",
            encoding="utf-8",
        )
        clean_gps = openmeta.read(str(path), include_xmp_sidecar=True)
        clean_result = clean_gps.translate_gps_metadata(
            longitude_to_exif=False, altitude_to_exif=False
        )
        assert clean_result.translation_result["source_properties"] == 0
        assert clean_result.translation_result["groups_translated"] == 0

        all_sources = clean_gps.translate_gps_metadata(
            source_mode=openmeta.MetadataGpsTranslationSourceMode.All,
            longitude_to_exif=False,
            altitude_to_exif=False,
        )
        del clean_gps  # Release mapped input files before Windows cleanup.
    assert all_sources.translation_result["source_properties"] == 1
    assert all_sources.translation_result["groups_translated"] == 1
    assert all_sources.translation_result["entries_added"] == 3


def _assert_payload_owned(document, expected_payload):
    for block_index in range(len(document.blocks)):
        try:
            payload = document.extract_payload(
                block_index, decompress=False
            )
        except RuntimeError:
            continue
        if payload == expected_payload:
            return
    raise AssertionError("document could not extract its snapshotted TIFF payload")


def main():
    assert "sidecars" in openmeta.read.__doc__
    assert "snapshot" in openmeta.read_bytes.__doc__
    assert "portable XMP" in openmeta.create_metadata.__doc__
    assert "DirtyOnly" in openmeta.Document.translate_gps_metadata.__doc__
    assert "replaced_exif_carriers" in openmeta.transfer_file.__doc__
    assert "replaced_xmp_carriers" in openmeta.transfer_snapshot_file.__doc__

    tiff = _small_tiff()

    from_bytes = openmeta.read_bytes(tiff)
    from_view = openmeta.read_bytes(memoryview(tiff), decompress=False)
    assert from_bytes.file_size == len(tiff)
    assert from_bytes.scan_status == openmeta.ScanStatus.Ok
    assert from_bytes.scan_written == from_view.scan_written
    assert from_bytes.entry_count == from_view.entry_count

    empty = openmeta.read_bytes(b"")
    assert empty.file_size == 0
    assert empty.scan_written == 0
    assert empty.entry_count == 0

    with tempfile.TemporaryDirectory() as temp_dir:
        path = Path(temp_dir) / "memory-parity.tif"
        path.write_bytes(tiff)
        from_path = openmeta.read(str(path))
        assert from_bytes.scan_status == from_path.scan_status
        assert from_bytes.scan_written == from_path.scan_written
        assert from_bytes.entry_count == from_path.entry_count
        assert from_bytes.exif_entries_decoded == from_path.exif_entries_decoded
        assert from_bytes[0].ifd == from_path[0].ifd
        assert from_bytes[0].tag == from_path[0].tag

        empty_path = Path(temp_dir) / "empty.tif"
        empty_path.write_bytes(b"")
        empty_from_path = openmeta.read(str(empty_path))
        assert empty.file_size == empty_from_path.file_size
        assert empty.scan_status == empty_from_path.scan_status
        assert empty.scan_written == empty_from_path.scan_written
        assert empty.entry_count == empty_from_path.entry_count
        del from_path, empty_from_path  # These documents own mapped file handles.

    mutable = bytearray(tiff)
    snapshotted = openmeta.read_bytes(mutable)
    mutable[:] = b"\0" * len(mutable)
    del mutable
    _assert_payload_owned(snapshotted, tiff)

    _expect_too_large(
        lambda: openmeta.read_bytes(tiff, max_file_bytes=len(tiff) - 1)
    )
    policy = openmeta.ResourcePolicy()
    policy.max_file_bytes = len(tiff) - 1
    _expect_too_large(lambda: openmeta.read_bytes(tiff, policy=policy))

    try:
        openmeta.read_bytes(memoryview(tiff)[::2])
    except (BufferError, TypeError):
        pass
    else:
        raise AssertionError("read_bytes accepted a non-contiguous buffer")

    try:
        openmeta.read_bytes(tiff, include_xmp_sidecar=True)
    except TypeError:
        pass
    else:
        raise AssertionError("read_bytes exposed filesystem sidecar discovery")

    _test_typed_authoring_and_editing()


if __name__ == "__main__":
    main()
