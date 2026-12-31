# SPDX-License-Identifier: Apache-2.0
"""Check wheel contents and the installed extension in an isolated environment."""

import ast
from pathlib import Path
import sys
from zipfile import ZipFile

import openmeta


def test_wheel(path):
    base = Path(openmeta.__file__).resolve().parent
    assert base.is_relative_to(Path(sys.prefix).resolve()), base
    assert Path(openmeta._impl.__file__).resolve().parent == base
    assert sys.prefix != sys.base_prefix
    with ZipFile(path) as wheel:
        names = wheel.namelist()
        roots = {name.split("/")[0] for name in names}
        assert roots == {"openmeta", f"openmeta-{openmeta.__version__}.dist-info"}, roots
        assert all(not name.endswith((".h", ".hpp", ".a", ".lib", ".cmake")) for name in names)
        assert any(name.startswith("openmeta/_openmeta.") and name.endswith((".so", ".pyd"))
                   for name in names)
        for name in ("__init__.py", "py.typed", "_openmeta.pyi", "python/metaread.py"):
            assert (base / name).read_bytes() == wheel.read("openmeta/" + name)

    tree = ast.parse((base / "_openmeta.pyi").read_text(encoding="utf-8"))
    names = {node.name: node for node in tree.body
             if isinstance(node, (ast.ClassDef, ast.FunctionDef))}
    for name in ("read_bytes", "create_metadata_store", "metadata_typed_exif_key",
                 "parse_metadata_template", "create_metadata_text_frames", "create_metadata_exv",
                 "metadata_typed_comment_key", "metadata_typed_png_text_key",
                 "metadata_creation_angle", "GpsPositionEditResult", "GpsXmpPolicy",
                 "edit_gps_position_file", "edit_gps_position_bytes", "Document",
                 "XmpContainerKind", "TransferProjectionOptions", "Entry"):
        assert name in names and hasattr(openmeta, name), name
    template = names["parse_metadata_template"]
    assert ast.unparse(template.args.args[0].annotation) == "str | bytes"
    assert ast.unparse(template.returns) == "tuple[tuple[str, str], ...]"
    assert ast.unparse(names["create_metadata_text_frames"].returns) == "bytes"
    assert ast.unparse(names["create_metadata_exv"].returns) == "bytes"
    assert "tuple[str, str]" in ast.unparse(names["create_metadata_exv"].args.args[0].annotation)
    for name in ("edit_gps_position_file", "edit_gps_position_bytes"):
        function = names[name]
        keywords = {arg.arg for arg in function.args.kwonlyargs}
        assert {"latitude_deg", "longitude_deg", "second_decimals", "xmp_policy"} <= keywords
        assert ("output_path" in keywords) == name.endswith("_file")
        assert "GpsPositionEditResult" in ast.unparse(function.returns)
    for function, expected in (("metadata_typed_text", "str"), ("metadata_typed_integer", "int")):
        arg = next(item for item in names[function].args.args if item.arg == "value")
        assert ast.unparse(arg.annotation) == expected
    document = {node.name: node for node in names["Document"].body
                if isinstance(node, ast.FunctionDef)}
    for name in ("edit_metadata_typed", "translate_gps_metadata", "translation_result",
                 "xmp_only", "xmp_read_complete"):
        assert name in document and hasattr(openmeta.Document, name), name
    assert "dict" in ast.unparse(document["translation_result"].returns)
    assert "Document" in ast.unparse(document["xmp_only"].returns)
    for function in ("read", "read_bytes", "read_transfer_source_snapshot_bytes",
                     "read_transfer_source_snapshot_file", "transfer_probe", "transfer_file",
                     "unsafe_transfer_probe", "unsafe_transfer_file", "transfer_snapshot_probe",
                     "transfer_snapshot_file", "unsafe_transfer_snapshot_probe",
                     "unsafe_transfer_snapshot_file"):
        arguments = names[function].args
        last = (arguments.args + arguments.kwonlyargs)[-1]
        assert last.arg == "preserve_custom_xmp_structures", function
        assert ast.unparse(last.annotation) == "bool", function
    for cls, member in (("Entry", "xmp_container_kind"),
                        ("TransferProjectionOptions", "xmp_image_data_unchanged")):
        assert hasattr(getattr(openmeta, cls), member)
        assert any(isinstance(node, ast.FunctionDef) and node.name == member
                   for node in names[cls].body)
    print("Verified Python wheel", path.name, len(names), "public definitions")


if __name__ == "__main__":
    test_wheel(Path(sys.argv[1]))
