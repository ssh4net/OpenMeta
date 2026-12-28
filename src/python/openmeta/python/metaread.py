#!/usr/bin/env python3

from __future__ import annotations

import argparse
import math
import re
import sys
from collections import defaultdict
from typing import Iterable, Tuple

if __package__:
    from ._console import console_print as _console_print
    from ._console import console_stderr_write as _console_stderr_write
    from ._console import terminal_text as _terminal_text
else:
    from _console import console_print as _console_print
    from _console import console_stderr_write as _console_stderr_write
    from _console import terminal_text as _terminal_text


try:
    import openmeta
except ModuleNotFoundError:
    _console_stderr_write("error: Python module 'openmeta' was not found.\n")
    _console_stderr_write("Run this script with the same Python environment where the OpenMeta wheel is installed.\n")
    _console_stderr_write("\n")
    _console_stderr_write("Examples:\n")
    _console_stderr_write("  uv run python -m openmeta.python.metaread <file>\n")
    _console_stderr_write("  /path/to/venv/bin/python -m openmeta.python.metaread <file>\n")
    raise SystemExit(2)


def _snake(name: str) -> str:
    return re.sub(r"(?<!^)([A-Z])", r"_\1", name).lower()


def _tiff_type_name(code: int) -> str:
    return {
        1: "BYTE",
        2: "ASCII",
        3: "SHORT",
        4: "LONG",
        5: "RATIONAL",
        6: "SBYTE",
        7: "UNDEFINED",
        8: "SSHORT",
        9: "SLONG",
        10: "SRATIONAL",
        11: "FLOAT",
        12: "DOUBLE",
        13: "IFD",
        16: "LONG8",
        17: "SLONG8",
        18: "IFD8",
        129: "UTF8",
    }.get(code, "UNKNOWN")


def _fmt_float(x: float) -> str:
    if math.isnan(x):
        return "nan"
    if math.isinf(x):
        return "inf" if x > 0 else "-inf"
    return f"{x:.6f}".rstrip("0").rstrip(".")


def _rational_to_decimal(n: int, d: int) -> str:
    if d == 0:
        return "inf"
    try:
        return _fmt_float(float(n) / float(d))
    except Exception:
        return "nan"


def _truncate_cell(s: str, max_chars: int) -> str:
    if max_chars <= 0:
        return _terminal_text(s)
    # Each code point occupies at least one printable column. Limit the
    # conversion itself even when the stored property is much larger.
    safe = _terminal_text(s[:max_chars])
    if len(s) <= max_chars and len(safe) <= max_chars:
        return safe
    if max_chars <= 3:
        return safe[:max_chars]
    return safe[:max_chars - 3] + "..."


def _corrupted_text_placeholder(escaped: str) -> str:
    return f"<CORRUPTED_TEXT:unsafe_console_text:{escaped}>"


def _fourcc_str(v: int) -> str:
    b = bytes([(v >> 24) & 0xFF, (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF])
    if all(0x20 <= c <= 0x7E for c in b):
        return b.decode("ascii", errors="replace")
    return f"0x{v:08X}"


def _icc_header_field_name(offset: int) -> str:
    return {
        0: "profile_size",
        4: "cmm_type",
        8: "version",
        12: "class",
        16: "data_space",
        20: "pcs",
        24: "date_time",
        36: "signature",
        40: "platform",
        44: "flags",
        48: "manufacturer",
        52: "model",
        56: "attributes",
        64: "rendering_intent",
        68: "pcs_illuminant",
        80: "creator",
        84: "profile_id",
    }.get(offset, "-")


def _icc_header_is_fourcc(offset: int) -> bool:
    return offset in {
        4,   # cmm_type
        12,  # class
        16,  # data_space
        20,  # pcs
        36,  # signature
        40,  # platform
        48,  # manufacturer
        52,  # model
        80,  # creator
    }


def _photoshop_resource_name(rid: int) -> str:
    return {
        0x0404: "IPTC_NAA",
        0x0422: "EXIF_DATA_1",
        0x0423: "EXIF_DATA_3",
    }.get(rid, "-")


def _looks_ascii(data: bytes) -> bool:
    if not data:
        return False
    if b"\x00" in data:
        return False
    for c in data:
        if c < 0x09 or (0x0D < c < 0x20) or c > 0x7E:
            return False
    return True


def _val_type(e: openmeta.Entry) -> str:
    if e.key_kind == openmeta.MetaKeyKind.XmpProperty:
        container_kind = e.xmp_container_kind
        if container_kind != openmeta.XmpContainerKind.None_:
            return container_kind.name
    k = e.value_kind
    if k == openmeta.MetaValueKind.Empty:
        return "-"
    if k == openmeta.MetaValueKind.Scalar:
        t = e.elem_type
        if t in (openmeta.MetaElementType.URational, openmeta.MetaElementType.SRational):
            return t.name.lower()
        if t in (openmeta.MetaElementType.F32, openmeta.MetaElementType.F64):
            return "f"
        if t.name.startswith("U"):
            return "u"
        if t.name.startswith("I"):
            return "i"
        return t.name.lower()
    if k == openmeta.MetaValueKind.Array:
        return f"array[{e.count}]"
    if k == openmeta.MetaValueKind.Text:
        return f"text[{e.count}]"
    if k == openmeta.MetaValueKind.Bytes:
        return f"bytes[{e.count}]"
    return k.name.lower()


def _format_value(e: openmeta.Entry, *, max_elements: int, max_bytes: int) -> Tuple[str, str]:
    v = e.value(max_elements=max_elements, max_bytes=max_bytes)

    if v is None:
        return "-", "-"

    if isinstance(v, bytes):
        if e.key_kind == openmeta.MetaKeyKind.IptcDataset and _looks_ascii(v):
            raw_hex = openmeta.hex_bytes(v, max_bytes=int(max_bytes))
            text, dangerous = openmeta.console_text(v, max_bytes=int(max_bytes))
            val = text if not dangerous else _corrupted_text_placeholder(text)
            return raw_hex, val

        if e.key_kind == openmeta.MetaKeyKind.IccHeaderField and len(v) == 4 and _looks_ascii(v):
            raw_hex = openmeta.hex_bytes(v, max_bytes=int(max_bytes))
            return raw_hex, v.decode("ascii", errors="replace")

        if e.value_kind == openmeta.MetaValueKind.Text:
            raw, dangerous = openmeta.console_text(v, max_bytes=int(max_bytes))
            val = raw if not dangerous else _corrupted_text_placeholder(raw)
            return raw, val

        if e.key_kind == openmeta.MetaKeyKind.IccTag:
            raw = openmeta.hex_bytes(v, max_bytes=int(max_bytes))
            try:
                rendered = openmeta.icc_render_value(
                    int(e.icc_tag_signature),
                    v,
                    max_values=int(max_elements),
                    max_text_bytes=int(max_bytes),
                )
                if isinstance(rendered, str) and rendered:
                    return raw, rendered
            except Exception:
                pass
            return raw, raw

        raw = openmeta.hex_bytes(v, max_bytes=int(max_bytes))
        return raw, raw

    if isinstance(v, tuple) and len(v) == 2 and all(isinstance(x, int) for x in v):
        raw = f"{v[0]}/{v[1]}"
        val = _rational_to_decimal(v[0], v[1])
        return raw, val

    if isinstance(v, list):
        if v and isinstance(v[0], tuple) and len(v[0]) == 2:
            raw_parts = []
            val_parts = []
            for item in v:
                if not (isinstance(item, tuple) and len(item) == 2):
                    break
                n, d = item
                raw_parts.append(f"{n}/{d}")
                val_parts.append(_rational_to_decimal(int(n), int(d)))
            return ", ".join(raw_parts), ", ".join(val_parts)
        return ", ".join(str(x) for x in v), ", ".join(str(x) for x in v)

    if (
        isinstance(v, int)
        and e.key_kind == openmeta.MetaKeyKind.IccHeaderField
        and _icc_header_is_fourcc(int(e.icc_header_offset))
    ):
        return str(v), _fourcc_str(int(v))

    return str(v), str(v)


def _iter_exif_entries(doc: openmeta.Document) -> Iterable[openmeta.Entry]:
    for i in range(int(doc.entry_count)):
        e = doc[i]
        if e.key_kind == openmeta.MetaKeyKind.ExifTag:
            yield e


def _yes_no(value: object) -> str:
    return "yes" if bool(value) else "no"


def _print_phaseone_summary(doc: openmeta.Document) -> None:
    geometry = doc.phaseone_raw_geometry()
    if geometry["status"] != openmeta.PhaseOneRawGeometryStatus.MissingField:
        _console_print(
            "phaseone_raw_geometry={status} sensor={sw}x{sh} "
            "active=({ax},{ay},{aw},{ah}) margins=({rm},{bm})".format(
                status=geometry["status_name"],
                sw=int(geometry["sensor_width"]),
                sh=int(geometry["sensor_height"]),
                ax=int(geometry["active_x"]),
                ay=int(geometry["active_y"]),
                aw=int(geometry["active_width"]),
                ah=int(geometry["active_height"]),
                rm=int(geometry["right_margin"]),
                bm=int(geometry["bottom_margin"]),
            )
        )

    raw = doc.phaseone_raw_processing()
    if int(raw["fields_seen"]) == 0:
        return

    black_level = _yes_no(raw["has_black_level"])
    if raw["has_black_level"]:
        black_level += f":{int(raw['black_level'])}"

    sensor_temp = _yes_no(raw["has_sensor_temperature_c"])
    if raw["has_sensor_temperature_c"]:
        sensor_temp += f":{_fmt_float(float(raw['sensor_temperature_c']))}"

    sensor_temp2 = _yes_no(raw["has_sensor_temperature2_c"])
    if raw["has_sensor_temperature2_c"]:
        sensor_temp2 += f":{_fmt_float(float(raw['sensor_temperature2_c']))}"

    raw_format = _yes_no(raw["has_raw_format"])
    if raw["has_raw_format"]:
        raw_format += f":{int(raw['raw_format'])}"

    _console_print(
        "phaseone_raw_processing={status} fields_seen={seen} "
        "fields_decoded={decoded} invalid_fields={invalid} "
        "color_matrix1={cm1} color_matrix2={cm2} wb_rgb_levels={wb} "
        "black_level={black} sensor_temperature_c={temp} "
        "sensor_temperature2_c={temp2} raw_format={raw_format} "
        "raw_data_bytes={raw_data} strip_offsets_bytes={strip_offsets} "
        "black_level_data_bytes={black_data} "
        "sensor_calibration_entries={cal_entries} "
        "sensor_calibration_payload_bytes={cal_bytes} "
        "sensor_defects_bytes={defects} flat_field_bytes={flat} "
        "linearization_coefficients={linear}".format(
            status=raw["status_name"],
            seen=int(raw["fields_seen"]),
            decoded=int(raw["fields_decoded"]),
            invalid=int(raw["invalid_fields"]),
            cm1=_yes_no(raw["has_color_matrix1"]),
            cm2=_yes_no(raw["has_color_matrix2"]),
            wb=_yes_no(raw["has_wb_rgb_levels"]),
            black=black_level,
            temp=sensor_temp,
            temp2=sensor_temp2,
            raw_format=raw_format,
            raw_data=int(raw["raw_data_bytes"]),
            strip_offsets=int(raw["strip_offsets_bytes"]),
            black_data=int(raw["black_level_data_bytes"]),
            cal_entries=int(raw["sensor_calibration_entry_count"]),
            cal_bytes=int(raw["sensor_calibration_payload_bytes"]),
            defects=int(raw["sensor_defects_bytes"]),
            flat=int(raw["flat_field_bytes"]),
            linear=int(raw["linearization_coefficients_count"]),
        )
    )


def _print_vendor_raw_summaries(doc: openmeta.Document) -> None:
    families = (
        openmeta.VendorRawProcessingFamily.Sony,
        openmeta.VendorRawProcessingFamily.Canon,
        openmeta.VendorRawProcessingFamily.Nikon,
        openmeta.VendorRawProcessingFamily.Fujifilm,
        openmeta.VendorRawProcessingFamily.Pentax,
        openmeta.VendorRawProcessingFamily.Panasonic,
        openmeta.VendorRawProcessingFamily.Olympus,
        openmeta.VendorRawProcessingFamily.Kodak,
        openmeta.VendorRawProcessingFamily.Minolta,
        openmeta.VendorRawProcessingFamily.Sigma,
        openmeta.VendorRawProcessingFamily.Samsung,
        openmeta.VendorRawProcessingFamily.Ricoh,
        openmeta.VendorRawProcessingFamily.Apple,
        openmeta.VendorRawProcessingFamily.Dji,
        openmeta.VendorRawProcessingFamily.Google,
        openmeta.VendorRawProcessingFamily.Flir,
        openmeta.VendorRawProcessingFamily.Casio,
        openmeta.VendorRawProcessingFamily.Sanyo,
        openmeta.VendorRawProcessingFamily.KyoceraRaw,
        openmeta.VendorRawProcessingFamily.Reconyx,
        openmeta.VendorRawProcessingFamily.Hp,
        openmeta.VendorRawProcessingFamily.Jvc,
        openmeta.VendorRawProcessingFamily.Ge,
        openmeta.VendorRawProcessingFamily.Motorola,
        openmeta.VendorRawProcessingFamily.Nintendo,
        openmeta.VendorRawProcessingFamily.Microsoft,
    )
    for family in families:
        summary = doc.vendor_raw_processing(family)
        if int(summary["fields_seen"]) == 0:
            continue
        _console_print(
            "vendor_raw_processing[{family}]=fields_seen={seen} "
            "color={color} white_balance={wb} geometry={geometry} "
            "storage={storage} lens_correction={lens} raw_data={raw} "
            "sensor={sensor} private_table={private}".format(
                family=summary["family_name"],
                seen=int(summary["fields_seen"]),
                color=int(summary["color_fields"]),
                wb=int(summary["white_balance_fields"]),
                geometry=int(summary["geometry_fields"]),
                storage=int(summary["storage_fields"]),
                lens=int(summary["lens_correction_fields"]),
                raw=int(summary["raw_data_fields"]),
                sensor=int(summary["sensor_fields"]),
                private=int(summary["private_table_fields"]),
            )
        )


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(prog="metaread.py")
    ap.add_argument("files", nargs="+")
    ap.add_argument("--no-build-info", action="store_true", help="hide OpenMeta build info header")
    ap.add_argument("--no-blocks", action="store_true", help="hide container block summary")
    ap.add_argument("--no-pointer-tags", action="store_true", help="do not store pointer tags")
    ap.add_argument("--makernotes", action="store_true", help="attempt MakerNote decode (best-effort)")
    ap.add_argument("--no-decompress", action="store_true", help="do not decompress payloads")
    ap.add_argument("--xmp-sidecar", action="store_true", help="also read sidecar XMP (<file>.xmp, <basename>.xmp)")
    ap.add_argument(
        "--preserve-custom-xmp-structures",
        action="store_true",
        help="decode bounded custom XMP containers and report strict XMP failures",
    )
    ap.add_argument("--max-elements", type=int, default=16, help="max array elements to print")
    ap.add_argument("--max-bytes", type=int, default=256, help="max bytes to print for text/bytes")
    ap.add_argument("--max-cell-chars", type=int, default=32, help="max chars per table cell")
    ap.add_argument(
        "--max-file-bytes",
        type=int,
        default=0,
        help="optional file mapping cap in bytes (0=unlimited)",
    )
    args = ap.parse_args(argv)
    if args.max_cell_chars < 0:
        ap.error("--max-cell-chars must be nonnegative")

    if not args.no_build_info:
        l1, l2 = openmeta.info_lines()
        _console_print(l1)
        _console_print(l2)
        _console_print(openmeta.python_info_line())

    exit_code = 0
    for path in args.files:
        doc = openmeta.read(
            path,
            include_pointer_tags=not args.no_pointer_tags,
            decode_makernote=bool(args.makernotes),
            decompress=not args.no_decompress,
            include_xmp_sidecar=bool(args.xmp_sidecar),
            max_file_bytes=int(args.max_file_bytes),
            preserve_custom_xmp_structures=bool(
                args.preserve_custom_xmp_structures
            ),
        )

        _console_print(f"== {path}")
        _console_print(f"size={doc.file_size}")
        _console_print(f"scan={_snake(doc.scan_status.name)} written={doc.scan_written} needed={doc.scan_needed}")

        if not args.no_blocks:
            for i, b in enumerate(doc.blocks):
                _console_print(
                    "block[{i}] format={fmt} kind={kind} comp={comp} chunking={chunk} "
                    "id=0x{id:08X} outer=({oo},{os}) data=({do},{ds})".format(
                        i=i,
                        fmt=_snake(b.format.name),
                        kind=_snake(b.kind.name),
                        comp=_snake(b.compression.name),
                        chunk=_snake(b.chunking.name),
                        id=int(b.id),
                        oo=int(b.outer_offset),
                        os=int(b.outer_size),
                        do=int(b.data_offset),
                        ds=int(b.data_size),
                    )
                )

        _console_print(
            f"exif={_snake(doc.exif_status.name)} ifds_decoded={doc.exif_ifds_decoded} "
            f"exr={_snake(doc.exr_status.name)} exr_parts={doc.exr_parts_decoded} exr_entries={doc.exr_entries_decoded} "
            f"xmp={_snake(doc.xmp_status.name)} xmp_entries={doc.xmp_entries_decoded} "
            f"entries={doc.entry_count} blocks={doc.block_count}"
        )
        if args.preserve_custom_xmp_structures and not doc.xmp_read_complete:
            _console_stderr_write(
                f"metaread: incomplete structured XMP read for '{path}' "
                f"(scan={_snake(doc.scan_status.name)} xmp={_snake(doc.xmp_status.name)})\n"
            )
            exit_code = 1
        if (
            doc.exif_status == openmeta.ExifDecodeStatus.LimitExceeded
            and doc.exif_limit_reason != openmeta.ExifLimitReason.None_
        ):
            _console_print(
                "exif_limit "
                f"reason={_snake(doc.exif_limit_reason.name)} "
                f"ifd_off={int(doc.exif_limit_ifd_offset)} "
                f"tag=0x{int(doc.exif_limit_tag):04X}"
            )
        _print_phaseone_summary(doc)
        _print_vendor_raw_summaries(doc)

        by_block: dict[int, list[openmeta.Entry]] = defaultdict(list)
        for i in range(int(doc.entry_count)):
            e = doc[i]
            by_block[int(e.origin_block)].append(e)

        for block_id in sorted(by_block.keys()):
            entries = by_block[block_id]
            entries.sort(key=lambda x: int(x.origin_order))

            if entries and entries[0].key_kind == openmeta.MetaKeyKind.ExifTag:
                # Group by IFD token inside the EXIF block.
                by_ifd: dict[str, list[openmeta.Entry]] = defaultdict(list)
                for e in entries:
                    by_ifd[str(e.ifd or "")].append(e)

                for ifd, ifd_entries in sorted(by_ifd.items()):
                    width = 119
                    _console_print("=" * width)
                    _console_print(f" ifd={ifd} block={block_id} entries={len(ifd_entries)}")
                    _console_print("=" * width)
                    _console_print(
                        " idx | ifd    | name               | tag    | tag type     | count | type       | raw val                        | val"
                    )
                    _console_print("-" * width)

                    for idx, e in enumerate(ifd_entries):
                        tag = e.tag if e.tag is not None else 0
                        name = e.name if e.name is not None else "-"
                        ifd_short = (e.ifd or "-")[:6]

                        type_code = int(e.wire_type_code)
                        type_name = _tiff_type_name(type_code)
                        tag_type = f"{type_code}({type_name})"

                        raw, val = _format_value(e, max_elements=args.max_elements, max_bytes=args.max_bytes)
                        raw = _truncate_cell(raw, args.max_cell_chars)
                        val = _truncate_cell(val, args.max_cell_chars)

                        _console_print(
                            f"{idx:4d} | {ifd_short:<6} | {_truncate_cell(str(name), 18):<18} | "
                            f"0x{int(tag):04X} | {_truncate_cell(tag_type, 12):<12} | "
                            f"{int(e.wire_count):5d} | {_truncate_cell(_val_type(e), 10):<10} | "
                            f"{raw:<30} | {val}"
                        )
                    _console_print("=" * width)
                continue

            if entries and entries[0].key_kind == openmeta.MetaKeyKind.XmpProperty:
                width = 120
                _console_print("=" * width)
                _console_print(f" xmp block={block_id} entries={len(entries)}")
                _console_print("=" * width)
                _console_print(" idx | schema                 | path                   | type       | raw val                        | val")
                _console_print("-" * width)

                for idx, e in enumerate(entries):
                    schema = str(e.xmp_schema_ns or "-")
                    path_s = str(e.xmp_path or "-")

                    raw, val = _format_value(e, max_elements=args.max_elements, max_bytes=args.max_bytes)
                    raw = _truncate_cell(raw, args.max_cell_chars)
                    val = _truncate_cell(val, args.max_cell_chars)

                    _console_print(
                        f"{idx:4d} | {_truncate_cell(schema, 22):<22} | {_truncate_cell(path_s, 22):<22} | "
                        f"{_truncate_cell(_val_type(e), 10):<10} | {raw:<30} | {val}"
                    )
                _console_print("=" * width)
                continue

            # Generic non-EXIF block table.
            width = 100
            _console_print("=" * width)
            if entries:
                _console_print(f" kind={_snake(entries[0].key_kind.name)} block={block_id} entries={len(entries)}")
            else:
                _console_print(f" block={block_id} entries=0")
            _console_print("=" * width)
            _console_print(" idx | key            | name            | type       | raw val                        | val")
            _console_print("-" * width)

            for idx, e in enumerate(entries):
                key = "-"
                name = "-"
                if e.key_kind == openmeta.MetaKeyKind.IptcDataset:
                    key = f"{int(e.iptc_record)}:{int(e.iptc_dataset)}"
                elif e.key_kind == openmeta.MetaKeyKind.PhotoshopIrb:
                    key = f"0x{int(e.photoshop_resource_id):04X}"
                    name = _photoshop_resource_name(int(e.photoshop_resource_id))
                elif e.key_kind == openmeta.MetaKeyKind.IccHeaderField:
                    key = f"0x{int(e.icc_header_offset):X}"
                    name = _icc_header_field_name(int(e.icc_header_offset))
                elif e.key_kind == openmeta.MetaKeyKind.IccTag:
                    key = _fourcc_str(int(e.icc_tag_signature))
                    name = str(e.name or "-")
                elif e.key_kind == openmeta.MetaKeyKind.ExrAttribute:
                    key = f"part:{int(e.exr_part)}"
                    name = str(e.exr_name or "-")

                raw, val = _format_value(e, max_elements=args.max_elements, max_bytes=args.max_bytes)
                raw = _truncate_cell(raw, args.max_cell_chars)
                val = _truncate_cell(val, args.max_cell_chars)

                _console_print(
                    f"{idx:4d} | {_truncate_cell(key, 12):<12} | {_truncate_cell(name, 14):<14} | "
                    f"{_truncate_cell(_val_type(e), 10):<10} | {raw:<30} | {val}"
                )
            _console_print("=" * width)

    return exit_code


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
