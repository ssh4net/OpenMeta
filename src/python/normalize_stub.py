# SPDX-License-Identifier: Apache-2.0
"""Normalize generated Python signatures without changing runtime calls."""

import ast
import re
import sys
from pathlib import Path


def normalize(source: str) -> str:
    # A few C++ enums have a member named None. Python callers access it
    # through getattr. It cannot be declared or selected with dotted syntax.
    source = re.sub(r"(?m)^    None = [^\n]+\n", "", source)
    source = re.sub(r" = [\w.]+\.None(?=[,)])", " = ...", source)

    # The binding validates these arguments before allocating, so its
    # C++ signatures deliberately receive unconverted Python handles.
    typed_args = {
        "ifd": "str", "tag": "int", "schema_ns": "str", "property_path": "str",
        "numer": "int", "denom": "int", "part_index": "int", "name": "str",
        "record": "int", "dataset": "int", "offset": "int",
        "keyword": "str", "field": "str",
        "signature": "int", "kind": "XmpContainerKind",
        "max_output_bytes": "int",
        "values": "list[_Any] | tuple[_Any, ...]",
        "entries": "list[MetadataTypedEntry] | tuple[MetadataTypedEntry, ...]",
        "operations": "list[MetadataTypedEditOperation] | tuple[MetadataTypedEditOperation, ...]",
    }
    named_fields_type = (
        "list[tuple[str, str] | list[str]] | "
        "tuple[tuple[str, str] | list[str], ...]"
    )
    named_tags_type = "list[dict[str, str | bool | list[dict[str, str | int]]]]"

    # The established transfer APIs take a required output_path after many
    # defaults. Express it by keyword without changing positional calls at runtime.
    lines = source.splitlines(keepends=True)
    for i, line in enumerate(lines):
        if not line.lstrip().startswith("def "):
            continue
        # Keep the contents of general-purpose dictionaries dynamic, but
        # distinguish the translation counters from an unrestricted object.
        line = line.replace(" -> dict:", " -> dict[_Any, _Any]:")
        line = line.replace(" -> list:", " -> list[_Any]:")
        if line.lstrip().startswith(("def dump_xmp_portable(", "def dump_xmp_sidecar(")):
            line = line.replace("preferred_prefixes: object", "preferred_prefixes: dict[str, str]")
        if line.lstrip().startswith("def xmp_preferred_prefixes("):
            line = line.replace(" -> dict[_Any, _Any]:", " -> dict[str, str]:")
            line = line.replace(": object", ": dict[str, str]")
        if line.lstrip().startswith("def translation_result("):
            line = line.replace(" -> object:", " -> dict[str, int | str | bool] | None:")
        if line.startswith("def metadata_typed_text("):
            line = line.replace("value: object", "value: str")
        if line.startswith("def metadata_typed_float("):
            line = line.replace("value: object", "value: float")
        if line.startswith("def metadata_typed_integer("):
            line = line.replace("value: object", "value: int")
        if line.startswith("def metadata_typed_bytes("):
            line = line.replace("value: object", "value: bytes")
        if line.startswith("def parse_metadata_template("):
            line = line.replace("data: object", "data: str | bytes")
            line = line.replace("source_file: object", "source_file: str")
            line = line.replace(" -> tuple:", " -> tuple[tuple[str, str], ...]:")
        if line.lstrip().startswith((
            "def create_named_metadata(", "def create_missing_metadata(",
            "def edit_named_metadata(", "def create_metadata_exv(",
            "def create_metadata_text_frames(",
        )):
            for name in ("xmp_namespaces", "xmp_fields"):
                line = line.replace(f"{name}: object | None", f"{name}: dict[str, str] | None")
                line = line.replace(f"{name}: object", f"{name}: dict[str, str] | None")
            line = line.replace("fields: object", f"fields: {named_fields_type}")
        if line.startswith(("def create_missing_metadata(", "def edit_named_metadata(data:")):
            line = line.replace("data: object", "data: bytes")
            line = line.replace(
                " -> tuple[bytes, dict]:",
                " -> tuple[bytes, dict[str, int]]:",
            )
        if line.startswith("def metadata_creation_tags("):
            line = line.replace(" -> list[_Any]:", f" -> {named_tags_type}:")
            line = line.replace(" -> list:", f" -> {named_tags_type}:")
        if line.lstrip().startswith(("def metadata_typed_", "def create_metadata_store(",
                                      "def edit_metadata_typed(",
                                      "def serialize_iptc_iim(",
                                      "def serialize_icc_profile(")):
            for name, annotation in typed_args.items():
                line = line.replace(f"{name}: object", f"{name}: {annotation}")
        if ", *, " not in line and re.match(r"def (?:unsafe_)?transfer_(?:snapshot_)?file\(", line):
            line = line.replace(", output_path: str,", ", *, output_path: str,")
        lines[i] = line
    result = "".join(lines)
    tree = ast.parse(result)
    # Leave the module docstring and any future imports at the top.
    first = next(node for node in tree.body
                 if not isinstance(node, (ast.Expr, ast.Import, ast.ImportFrom)))
    lines.insert(first.lineno - 1, "from typing import Any as _Any\n\n")
    return "".join(lines)


if __name__ == "__main__":
    raw, output = map(Path, sys.argv[1:])
    output.write_text(normalize(raw.read_text(encoding="utf-8")), encoding="utf-8")
