#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check in-memory document snapshots and typed metadata editing bindings."""

import struct
import zlib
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


def _test_typed_iptc_icc_and_custom_xmp():
    element_type = openmeta.MetaElementType
    typed_entry = openmeta.metadata_typed_entry
    typed_text = openmeta.metadata_typed_text
    iptc_key = openmeta.metadata_typed_iptc_key(2, 5)
    icc_header_key = openmeta.metadata_typed_icc_header_key(80)
    icc_tag_key = openmeta.metadata_typed_icc_tag_key(0x7A7A7A31)
    icc_tag_bytes = b"data\x00\x00\x00\x00payload"

    families = openmeta.create_metadata_store(
        [
            typed_entry(iptc_key, typed_text("typed headline")),
            typed_entry(
                icc_header_key,
                openmeta.metadata_typed_integer(element_type.U32, 0x4F4D5441),
            ),
            typed_entry(
                icc_tag_key, openmeta.metadata_typed_bytes(icc_tag_bytes)
            ),
        ]
    )
    assert families[0].key_kind == openmeta.MetaKeyKind.IptcDataset
    assert (families[0].iptc_record, families[0].iptc_dataset) == (2, 5)
    assert families[0].value() == b"typed headline"
    assert families[1].key_kind == openmeta.MetaKeyKind.IccHeaderField
    assert families[1].icc_header_offset == 80
    assert families[1].value() == 0x4F4D5441
    assert families[2].key_kind == openmeta.MetaKeyKind.IccTag
    assert families[2].icc_tag_signature == 0x7A7A7A31
    assert families[2].value() == icc_tag_bytes
    assert iptc_key.iptc_record == 2 and iptc_key.iptc_dataset == 5
    assert icc_header_key.icc_header_offset == 80
    assert icc_tag_key.icc_tag_signature == 0x7A7A7A31
    assert families.serialize_iptc_iim() == (
        b"\x1c\x02\x05\x00\x0e" + b"typed headline"
    )
    assert openmeta.create_metadata_store([]).serialize_iptc_iim() == b""

    def expect_runtime_error(call, text):
        try:
            call()
        except RuntimeError as error:
            assert text in str(error), str(error)
        else:
            raise AssertionError(f"operation did not fail with {text}")

    def expect_value_error(call, text):
        try:
            call()
        except ValueError as error:
            assert text in str(error), str(error)
        else:
            raise AssertionError(f"operation did not fail with {text}")

    expect_runtime_error(
        lambda: families.serialize_iptc_iim(max_output_bytes=18),
        "limit_exceeded",
    )
    expect_value_error(
        lambda: families.serialize_iptc_iim(max_output_bytes=0),
        "serialization limit",
    )
    try:
        families.serialize_iptc_iim(64)
    except TypeError:
        pass
    else:
        raise AssertionError("serializer output limit was not keyword-only")
    scalar_iptc = openmeta.create_metadata_store(
        [
            typed_entry(
                iptc_key,
                openmeta.metadata_typed_integer(element_type.U8, 7),
            )
        ]
    )
    expect_runtime_error(scalar_iptc.serialize_iptc_iim, "invalid_metadata")

    for invalid_call in (
        lambda: openmeta.metadata_typed_iptc_key(256, 5),
        lambda: openmeta.metadata_typed_iptc_key(2, 256),
        lambda: openmeta.metadata_typed_icc_header_key(1 << 32),
        lambda: openmeta.metadata_typed_icc_tag_key(1 << 32),
        lambda: openmeta.metadata_typed_bytes("not bytes"),
        lambda: openmeta.metadata_typed_bytes(b"long", max_bytes=3),
    ):
        try:
            invalid_call()
        except (ValueError, OverflowError):
            pass
        else:
            raise AssertionError("invalid typed metadata input was accepted")

    schema = "urn:openmeta:python:typed-structure:1"
    container = openmeta.metadata_typed_xmp_container
    xmp_key = openmeta.metadata_typed_xmp_key
    structures = openmeta.create_metadata_store(
        [
            container(schema, "Record", openmeta.XmpContainerKind.Struct),
            container(schema, "Record/Contact", openmeta.XmpContainerKind.Struct),
            typed_entry(
                xmp_key(schema, "Record/Contact/Email"),
                typed_text("creator@example.test"),
            ),
            container(schema, "Record/Keywords", openmeta.XmpContainerKind.Bag),
            typed_entry(
                xmp_key(schema, "Record/Keywords[1]"), typed_text("night")
            ),
            typed_entry(
                xmp_key(schema, "Record/Keywords[2]"), typed_text("night")
            ),
            typed_entry(
                xmp_key(schema, "Record/Keywords[3]"), typed_text("city")
            ),
            container(schema, "Record/Steps", openmeta.XmpContainerKind.Seq),
            typed_entry(
                xmp_key(schema, "Record/Steps[1]"), typed_text("capture")
            ),
            typed_entry(
                xmp_key(schema, "Record/Steps[2]"), typed_text("edit")
            ),
            container(schema, "Record/Labels", openmeta.XmpContainerKind.LangAlt),
            typed_entry(
                xmp_key(schema, "Record/Labels[@xml:lang=x-default]"),
                typed_text("Night walk"),
            ),
            typed_entry(
                xmp_key(schema, "Record/Labels[@xml:lang=en-US]"),
                typed_text("Evening walk"),
            ),
        ]
    )
    expected_kinds = {
        "Record": openmeta.XmpContainerKind.Struct,
        "Record/Contact": openmeta.XmpContainerKind.Struct,
        "Record/Keywords": openmeta.XmpContainerKind.Bag,
        "Record/Steps": openmeta.XmpContainerKind.Seq,
        "Record/Labels": openmeta.XmpContainerKind.LangAlt,
    }
    actual_kinds = {
        item.xmp_path: item.xmp_container_kind
        for item in structures
        if item.xmp_schema_ns == schema
        and item.xmp_container_kind != openmeta.XmpContainerKind.None_
    }
    assert actual_kinds == expected_kinds

    def xmp_value(document, path):
        matches = [
            item
            for item in document
            if item.xmp_schema_ns == schema and item.xmp_path == path
        ]
        assert len(matches) == 1
        return matches[0].value()

    assert xmp_value(structures, "Record/Contact/Email") == b"creator@example.test"

    try:
        container(schema, "Record/Invalid", openmeta.XmpContainerKind.None_)
    except ValueError as error:
        assert "Struct, Bag, Seq, or LangAlt" in str(error)
    else:
        raise AssertionError("None was accepted as a custom XMP container")

    packet, _ = structures.dump_xmp_portable(
        include_exif=False,
        include_existing_xmp=True,
        include_iptc=False,
        existing_namespace_policy=openmeta.XmpExistingNamespacePolicy.PreserveCustom,
    )
    assert packet
    if openmeta.build_info()["has_expat"]:
        with tempfile.TemporaryDirectory() as temp_dir:
            path = Path(temp_dir) / "typed-structure.tif"
            path.write_bytes(_small_tiff())
            path.with_suffix(".xmp").write_bytes(packet)
            restored = openmeta.read(
                str(path),
                include_xmp_sidecar=True,
                preserve_custom_xmp_structures=True,
            )
            restored_kinds = {
                item.xmp_path: item.xmp_container_kind
                for item in restored
                if item.xmp_schema_ns == schema
                and item.xmp_container_kind != openmeta.XmpContainerKind.None_
            }
            assert restored_kinds == expected_kinds
            assert xmp_value(restored, "Record/Contact/Email") == b"creator@example.test"
            assert xmp_value(restored, "Record/Labels[@xml:lang=en-US]") == b"Evening walk"
            bag_values = [
                item.value()
                for item in restored
                if item.xmp_schema_ns == schema
                and item.xmp_path.startswith("Record/Keywords[")
            ]
            assert bag_values.count(b"night") == 2
            assert bag_values.count(b"city") == 1
            seq_values = {
                item.xmp_path: item.value()
                for item in restored
                if item.xmp_schema_ns == schema
                and item.xmp_path.startswith("Record/Steps[")
            }
            assert [
                seq_values["Record/Steps[1]"],
                seq_values["Record/Steps[2]"],
            ] == [b"capture", b"edit"]
            assert xmp_value(
                restored, "Record/Labels[@xml:lang=x-default]"
            ) == b"Night walk"
            del restored  # Release the mapped TIFF before removing the temporary directory.

    complete_icc = openmeta.create_metadata_store(
        [
            typed_entry(
                openmeta.metadata_typed_icc_header_key(8),
                openmeta.metadata_typed_integer(element_type.U32, 0x04400000),
            ),
            typed_entry(
                openmeta.metadata_typed_icc_header_key(12),
                openmeta.metadata_typed_integer(element_type.U32, 0x6D6E7472),
            ),
            typed_entry(
                openmeta.metadata_typed_icc_header_key(16),
                openmeta.metadata_typed_integer(element_type.U32, 0x52474220),
            ),
            typed_entry(
                openmeta.metadata_typed_icc_header_key(20),
                openmeta.metadata_typed_integer(element_type.U32, 0x58595A20),
            ),
            typed_entry(
                openmeta.metadata_typed_icc_header_key(24),
                openmeta.metadata_typed_array(
                    element_type.U16, [2026, 11, 2, 3, 4, 5]
                ),
            ),
            typed_entry(
                openmeta.metadata_typed_icc_header_key(68),
                openmeta.metadata_typed_array(
                    element_type.SRational,
                    [(63190, 65536), (65536, 65536), (54061, 65536)],
                ),
            ),
            typed_entry(
                openmeta.metadata_typed_icc_header_key(84),
                openmeta.metadata_typed_bytes(bytes(range(16))),
            ),
            typed_entry(icc_tag_key, openmeta.metadata_typed_bytes(icc_tag_bytes)),
        ]
    )
    icc_profile = complete_icc.serialize_icc_profile()
    assert int.from_bytes(icc_profile[:4], "big") == len(icc_profile)
    assert icc_profile[36:40] == b"acsp"
    assert icc_profile[84:100] == bytes(16)
    assert int.from_bytes(icc_profile[128:132], "big") == 1
    tag_signature, tag_offset, tag_size = struct.unpack(
        ">III", icc_profile[132:144]
    )
    assert tag_signature == 0x7A7A7A31
    assert icc_profile[tag_offset : tag_offset + tag_size] == icc_tag_bytes
    expect_runtime_error(
        lambda: complete_icc.serialize_icc_profile(
            max_output_bytes=len(icc_profile) - 1
        ),
        "limit_exceeded",
    )

    expect_value_error(
        lambda: openmeta.create_metadata_store(
            [
                typed_entry(
                    icc_tag_key,
                    openmeta.metadata_typed_bytes(
                        b"data\x01\x00\x00\x00payload"
                    ),
                )
            ],
            validate=False,
        ),
        "invalid_value",
    )
    incomplete_icc = openmeta.create_metadata_store(
        [typed_entry(icc_tag_key, openmeta.metadata_typed_bytes(icc_tag_bytes))]
    )
    expect_runtime_error(
        incomplete_icc.serialize_icc_profile, "invalid_metadata"
    )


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


def _test_metadata_names():
    def chunk(kind, data):
        checksum = zlib.crc32(kind + data)
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", checksum)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 0, 0, 0, 0))
    png += chunk(b"tEXt", b"Caf\xe9\x00sample")
    png += chunk(b"IDAT", zlib.compress(b"\x00\x80"))
    png += chunk(b"IEND", b"")
    document = openmeta.read_bytes(png)
    keywords = [entry for entry in document if entry.png_text_keyword is not None]
    assert [entry.png_text_keyword for entry in keywords] == ["Café"]
    assert keywords[0].name == "Café"

    exr = struct.pack("<II", 20000630, 2)
    exr += b"owner\xff\x00string\x00" + struct.pack("<I", 4) + b"OM-A\x00"
    document = openmeta.read_bytes(exr)
    names = [entry for entry in document if entry.exr_name is not None]
    assert len(names) == 1
    assert names[0].exr_name.encode("utf-8", "surrogateescape") == b"owner\xff"
    assert names[0].name == names[0].exr_name


def main():
    _test_metadata_names()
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
    assert from_bytes.decode_passes == 1
    assert from_bytes.decode_work_bytes > 0
    assert from_bytes.decompressed_bytes == 0
    assert from_bytes.jumbf_semantic_work_used == 0
    assert from_bytes.jumbf_cbor_key_path_bytes_used == 0
    constrained = openmeta.ResourcePolicy()
    constrained.max_total_decode_work_bytes = 1
    for limits in (
        constrained.icc_limits,
        constrained.iptc_limits,
        constrained.photoshop_irb_limits,
        constrained.exr_limits,
    ):
        assert limits.max_total_entries == 200000
        assert limits.max_arena_bytes == 64 * 1024 * 1024
        limits.max_total_entries = 12
        limits.max_arena_bytes = 1024
    assert constrained.photoshop_irb_limits.max_total_entries == 12
    assert constrained.icc_limits.max_arena_bytes == 1024
    assert constrained.jumbf_limits.max_cbor_key_path_bytes == 16 * 1024
    assert constrained.jumbf_limits.max_total_cbor_key_path_bytes == 16 * 1024 * 1024
    limited = openmeta.read_bytes(tiff, policy=constrained)
    assert limited.payload_status == openmeta.PayloadStatus.LimitExceeded
    assert limited.decode_work_bytes <= 1
    assert limited.entry_count == 0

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

        sidecar = path.with_suffix(".xmp")
        packet = (
            b"<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
            b"<r:Description xmlns:p='http://ns.adobe.com/xap/1.0/' "
            b"p:Rating='4'/></r:RDF>"
        )
        sidecar.write_bytes(packet)
        tiny_packet = openmeta.ResourcePolicy()
        tiny_packet.xmp_limits.max_input_bytes = len(packet) - 1
        _expect_too_large(
            lambda: openmeta.read(str(path), include_xmp_sidecar=True, policy=tiny_packet)
        )
        tiny_packet.xmp_limits.max_input_bytes = len(packet)
        with_sidecar = openmeta.read(
            str(path), include_xmp_sidecar=True, policy=tiny_packet
        )
        if openmeta.build_info()["has_expat"]:
            assert with_sidecar.xmp_status == openmeta.XmpDecodeStatus.Ok
            assert with_sidecar.entry_count == from_path.entry_count + 1
            assert with_sidecar.decode_work_bytes > from_path.decode_work_bytes
            tiny_packet.max_total_decode_work_bytes = from_path.decode_work_bytes + 1
            limited_sidecar = openmeta.read(
                str(path), include_xmp_sidecar=True, policy=tiny_packet
            )
            assert limited_sidecar.xmp_status == openmeta.XmpDecodeStatus.LimitExceeded
            assert limited_sidecar.entry_count == from_path.entry_count
            assert limited_sidecar.decode_work_bytes <= tiny_packet.max_total_decode_work_bytes
            del limited_sidecar
        del with_sidecar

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
    _test_typed_iptc_icc_and_custom_xmp()


if __name__ == "__main__":
    main()
