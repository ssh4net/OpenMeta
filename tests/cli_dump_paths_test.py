#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path


def _jpeg() -> bytes:
    return bytes((0xFF, 0xD8, 0xFF, 0xD9))


def _tiff_with_preview(preview: bytes) -> bytes:
    data = bytearray(b"II")
    data.extend((42, 0))
    data.extend((8, 0, 0, 0))
    data.extend((0, 0))
    data.extend((14, 0, 0, 0))
    data.extend((2, 0))
    data.extend((1, 2, 4, 0))
    data.extend((1, 0, 0, 0))
    data.extend((44, 0, 0, 0))
    data.extend((2, 2, 4, 0))
    data.extend((1, 0, 0, 0))
    data.extend((len(preview), 0, 0, 0))
    data.extend((0, 0, 0, 0))
    data.extend(preview)
    return bytes(data)


def _run(
    label: str,
    command: list[str],
    cwd: Path,
    expect_success: bool = True,
) -> subprocess.CompletedProcess[bytes]:
    result = subprocess.run(command, check=False, cwd=cwd, capture_output=True)
    if (result.returncode == 0) != expect_success:
        print(
            f"{label} failed: exit={result.returncode}\n"
            f"stdout:\n{result.stdout.decode(errors='replace')}\n"
            f"stderr:\n{result.stderr.decode(errors='replace')}",
            file=sys.stderr,
        )
    return result


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def _test_link_destination(command: list[str], case: Path, source: Path,
                           suffix: str, label: str) -> None:
    target = case / "existing-copy"
    original = b"keep the other file"
    target.write_bytes(original)
    for name, dest in [("live", target), ("missing", case / "no-file")]:
        link = case / (name + suffix)
        try:
            link.symlink_to(dest)
        except (NotImplementedError, OSError) as error:
            if os.name == "nt":
                print(f"{label} link checks unavailable on this host ({error})")
                return
            raise
        for flags in ([], ["--force"]):
            result = _run(
                f"{label} {name} output link",
                [*command, "--no-build-info", *flags, "--out", str(link), str(source)],
                case,
                expect_success=False,
            )
            _require(result.returncode != 0, f"{label} published to a link")
            _require(link.is_symlink(), f"{label} replaced the link")
            _require(target.read_bytes() == original, f"{label} changed a linked file")
            _require(not (case / "no-file").exists(), f"{label} created a linked file")
            _require(not list(case.glob("*.openmeta-tmp-*")), f"{label} left a temp file")


def _test_structured_xmp(command: list[str], root: Path, label: str) -> None:
    if len(command) == 1:
        tool = Path(command[0])
        reader = [str(tool.with_name("metaread" + tool.suffix))]
        info = _run(label, [*command, "--version"], root)
        _require(info.returncode == 0, f"{label}: version check failed")
        if b"expat" not in info.stdout + info.stderr:
            return
    else:
        import openmeta

        reader = [*command[:-1], "openmeta.python.metaread"]
        if not openmeta.build_info()["has_expat"]:
            return

    case = root / f"{label}-structured"
    case.mkdir()
    rdf = "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
    packet = (
        f'<rdf:RDF xmlns:rdf="{rdf}" xmlns:p="urn:studio:pass">'
        '<rdf:Description><p:Layers><rdf:Seq>'
        '<rdf:li rdf:parseType="Resource"><p:Name> first </p:Name></rdf:li>'
        '<rdf:li rdf:parseType="Resource"><p:Name>second</p:Name></rdf:li>'
        '</rdf:Seq></p:Layers><p:Empty><rdf:Bag/></p:Empty>'
        '</rdf:Description></rdf:RDF>'
    ).encode()
    source = case / "source.jpg"
    sidecar = case / "source.xmp"
    output = case / "result.xmp"
    source.write_bytes(_jpeg())
    read = [*reader, "--no-build-info", "--preserve-custom-xmp-structures"]
    empty = _run(label, [*read, str(source)], case)
    _require(empty.returncode == 0, f"{label}: a valid blank JPEG was rejected")
    sidecar.write_bytes(packet)
    viewed = _run(label, [*read, "--xmp-sidecar", str(source)], case)
    _require(viewed.returncode == 0, f"{label}: structured sidecar read failed")
    _require(all(k in viewed.stdout for k in (b"Seq", b"Bag", b"Struct")),
             f"{label}: table lost custom container kinds")
    standalone = _run(label, [*read, str(sidecar)], case)
    _require(standalone.returncode == 0 and b"Seq" in standalone.stdout,
             f"{label}: standalone structured XMP read failed")
    options = [
        *command, "--no-build-info", "--portable", "--preserve-custom-xmp-structures",
        "--portable-include-existing-xmp", "--xmp-existing-namespace-policy",
        "preserve_custom", "--force", "--out", str(output),
    ]
    result = _run(label, [*options, "--xmp-sidecar", str(source)], case)
    _require(result.returncode == 0, f"{label}: structured sidecar was rejected")
    xml = ET.fromstring(output.read_bytes())
    names = {"p": "urn:studio:pass", "rdf": rdf}
    records = xml.findall(".//p:Layers/rdf:Seq/rdf:li/p:Name", names)
    _require([item.text for item in records] == [" first ", "second"],
             f"{label}: lost record order or exact text")
    _require(xml.find(".//p:Empty/rdf:Bag", names) is not None,
             f"{label}: lost empty container")
    _require(sidecar.read_bytes() == packet, f"{label}: input sidecar changed")

    # Byte-identical providers describe one packet. The second sidecar is
    # mapped separately and must remain comparable after the first is closed.
    payload = b"http://ns.adobe.com/xap/1.0/\0" + packet
    payload = b"\xff\xe1" + (len(payload) + 2).to_bytes(2, "big") + payload
    other = source.with_name(source.name + ".xmp")
    other.write_bytes(packet)
    for embedded in (False, True):
        jpeg = _jpeg()
        source.write_bytes(jpeg[:2] + (payload if embedded else b"") + jpeg[2:])
        _run(label, [*read, "--xmp-sidecar", str(source)], case)
        _run(label, [*options, "--xmp-sidecar", str(source)], case)
        xml = ET.fromstring(output.read_bytes())
        records = xml.findall(".//p:Layers/rdf:Seq/rdf:li/p:Name", names)
        _require([item.text for item in records] == [" first ", "second"],
                 f"{label}: matching providers duplicated a structured packet")
    _require(other.read_bytes() == packet, f"{label}: extra sidecar changed")
    source.write_bytes(_jpeg())

    omit = [arg for arg in options if arg != "--portable-include-existing-xmp"]
    result = _run(label, [*omit, "--xmp-sidecar", str(source)], case)
    _require(result.returncode == 0, f"{label}: decode-only dump failed")
    xml = ET.fromstring(output.read_bytes())
    _require(xml.find(".//p:Layers", names) is None,
             f"{label}: structured decode implicitly enabled custom output")

    partial = packet.split(b"</rdf:Seq>")[0]
    for embedded in (False, True):
        if embedded:
            payload = b"http://ns.adobe.com/xap/1.0/\0" + partial
            source.write_bytes(b"\xff\xd8\xff\xe1" + (len(payload) + 2).to_bytes(2, "big")
                               + payload + b"\xff\xd9")
        else:
            sidecar.write_bytes(partial)
        output.write_bytes(b"previous packet")
        extra = [] if embedded else ["--xmp-sidecar"]
        failed = _run(label, [*read, *extra, str(source)], case, expect_success=False)
        _require(failed.returncode > 0, f"{label}: reader accepted incomplete XMP")
        result = _run(label, [*options, *extra, str(source)], case, expect_success=False)
        _require(result.returncode > 0, f"{label}: incomplete structured XML accepted")
        _require(output.read_bytes() == b"previous packet",
                 f"{label}: failed structured dump replaced output")


def _test_metadump(command: list[str], root: Path, label: str) -> None:
    _test_structured_xmp(command, root, label)
    case = root / f"{label}-two-inputs"
    case.mkdir()
    first = case / "first.jpg"
    second = case / "second.JPG"
    first.write_bytes(_jpeg())
    second_bytes = _jpeg() + b"second-input-marker"
    second.write_bytes(second_bytes)
    result = _run(
        f"{label}: existing positional inputs with --force",
        [*command, "--no-build-info", "--force", str(first), str(second)],
        case,
    )
    _require(result.returncode == 0, f"{label}: two input command failed")
    _require(second.read_bytes() == second_bytes, f"{label}: second input changed")
    _require(first.read_bytes() == _jpeg(), f"{label}: first input changed")
    _require(Path(str(first) + ".xmp").exists(), f"{label}: first sidecar missing")
    _require(Path(str(second) + ".xmp").exists(), f"{label}: second sidecar missing")

    case = root / f"{label}-existing-xmp-positional"
    case.mkdir()
    first = case / "first.jpg"
    second = case / "second.XMP"
    first.write_bytes(_jpeg())
    second_bytes = b"existing positional XMP input"
    second.write_bytes(second_bytes)
    result = _run(
        f"{label}: existing XMP positional input with --force",
        [*command, "--no-build-info", "--force", str(first), str(second)],
        case,
    )
    _require(result.returncode == 0, f"{label}: existing XMP input command failed")
    _require(
        second.read_bytes() == second_bytes,
        f"{label}: existing XMP positional input changed",
    )
    _require(
        Path(str(second) + ".xmp").exists(),
        f"{label}: existing XMP input sidecar missing",
    )

    case = root / f"{label}-fresh-uppercase"
    case.mkdir()
    source = case / "source.jpg"
    destination = case / "fresh.XMP"
    source.write_bytes(_jpeg())
    result = _run(
        f"{label}: fresh uppercase XMP shorthand",
        [*command, "--no-build-info", "--force", str(source), str(destination)],
        case,
    )
    _require(result.returncode == 0, f"{label}: fresh uppercase XMP failed")
    _require(
        destination.exists() and destination.stat().st_size > 0,
        f"{label}: fresh uppercase XMP was not created",
    )

    case = root / f"{label}-missing-photo"
    case.mkdir()
    source = case / "source.jpg"
    missing = case / "missing" / "photo.jpg"
    (case / "missing").mkdir()
    source.write_bytes(_jpeg())
    result = _run(
        f"{label}: missing photo remains an input",
        [*command, "--no-build-info", "--force", str(source), str(missing)],
        case,
        expect_success=False,
    )
    _require(result.returncode != 0, f"{label}: missing photo unexpectedly succeeded")
    _require(not missing.exists(), f"{label}: missing photo path was created as output")

    case = root / f"{label}-explicit-output"
    case.mkdir()
    source = case / "source.jpg"
    destination = case / "existing.xmp"
    source.write_bytes(_jpeg())
    result = _run(
        f"{label}: new explicit output",
        [*command, "--no-build-info", "--out", str(destination), str(source)],
        case,
    )
    _require(result.returncode == 0, f"{label}: new explicit output failed")
    _require(destination.stat().st_size > 0, f"{label}: empty explicit output")
    _require(not list(case.glob("*.openmeta-tmp-*")), f"{label}: leftover staging file")
    original = b"keep-existing-output"
    destination.write_bytes(original)
    result = _run(
        f"{label}: explicit output refusal",
        [*command, "--no-build-info", "--out", str(destination), str(source)],
        case,
        expect_success=False,
    )
    _require(result.returncode != 0, f"{label}: existing explicit output was accepted")
    _require(
        destination.read_bytes() == original,
        f"{label}: refused explicit output changed",
    )
    result = _run(
        f"{label}: explicit output with --force",
        [
            *command,
            "--no-build-info",
            "--force",
            "--out",
            str(destination),
            str(source),
        ],
        case,
    )
    _require(result.returncode == 0, f"{label}: forced explicit output failed")
    _require(
        destination.read_bytes() != original,
        f"{label}: forced explicit output was not written",
    )

    _test_link_destination(command, case, source, ".xmp", label)

    case = root / f"{label}-alias-current-input"
    case.mkdir()
    source = case / "source.jpg"
    source_bytes = _jpeg() + b"preserve-source"
    source.write_bytes(source_bytes)
    result = _run(
        f"{label}: explicit output aliases input",
        [*command, "--no-build-info", "--force", "--out", str(source), str(source)],
        case,
        expect_success=False,
    )
    _require(result.returncode != 0, f"{label}: output alias was accepted")
    _require(source.read_bytes() == source_bytes, f"{label}: aliased input changed")

    case = root / f"{label}-alias-another-input"
    case.mkdir()
    first = case / "first.jpg"
    second = case / "second.jpg"
    sidecar_alias = Path(str(first) + ".xmp")
    first.write_bytes(_jpeg())
    second_bytes = _jpeg() + b"other-input-preserved"
    second.write_bytes(second_bytes)
    try:
        os.link(second, sidecar_alias)
    except OSError:
        return
    result = _run(
        f"{label}: default sidecar aliases another input",
        [*command, "--no-build-info", "--force", str(first), str(second)],
        case,
        expect_success=False,
    )
    _require(result.returncode != 0, f"{label}: sidecar hardlink alias was accepted")
    _require(
        second.read_bytes() == second_bytes,
        f"{label}: another input changed through sidecar hardlink",
    )


def _test_preview_tool(command: list[str], root: Path, label: str) -> None:
    case = root / f"{label}-two-inputs"
    case.mkdir()
    first = case / "first.jpg"
    second = case / "second.JPG"
    first.write_bytes(_tiff_with_preview(_jpeg()))
    second_bytes = _tiff_with_preview(bytes((0xFF, 0xD8, 0xFF, 0xDA)))
    second.write_bytes(second_bytes)
    result = _run(
        f"{label}: existing positional inputs with --force",
        [*command, "--no-build-info", "--force", str(first), str(second)],
        case,
    )
    _require(result.returncode == 0, f"{label}: two preview inputs failed")
    _require(second.read_bytes() == second_bytes, f"{label}: second input changed")
    _require(
        Path(str(first) + ".thumb.000.jpg").exists(),
        f"{label}: first preview output missing",
    )
    _require(
        Path(str(second) + ".thumb.000.jpg").exists(),
        f"{label}: second preview output missing",
    )

    for index, (extension, preview) in enumerate(
        ((".JPG", _jpeg()), (".JPEG", _jpeg()), (".BIN", bytes((0, 1, 2, 3))))
    ):
        case = root / f"{label}-fresh-{index}"
        case.mkdir()
        source = case / "source.tif"
        destination = case / f"fresh{extension}"
        source.write_bytes(_tiff_with_preview(preview))
        result = _run(
            f"{label}: fresh uppercase {extension} shorthand",
            [*command, "--no-build-info", "--force", str(source), str(destination)],
            case,
        )
        _require(result.returncode == 0, f"{label}: fresh {extension} shorthand failed")
        _require(
            destination.read_bytes() == preview,
            f"{label}: fresh {extension} output content mismatch",
        )

    preview = _jpeg()

    case = root / f"{label}-explicit-output"
    case.mkdir()
    source = case / "source.tif"
    destination = case / "existing.jpg"
    source.write_bytes(_tiff_with_preview(preview))
    original = b"keep-existing-preview-output"
    destination.write_bytes(original)
    result = _run(
        f"{label}: explicit output refusal",
        [*command, "--no-build-info", "--out", str(destination), str(source)],
        case,
        expect_success=False,
    )
    _require(result.returncode != 0, f"{label}: existing output was accepted")
    _require(destination.read_bytes() == original, f"{label}: refused output changed")
    result = _run(
        f"{label}: explicit output with --force",
        [
            *command,
            "--no-build-info",
            "--force",
            "--out",
            str(destination),
            str(source),
        ],
        case,
    )
    _require(result.returncode == 0, f"{label}: forced output failed")
    _require(
        destination.read_bytes() == preview, f"{label}: forced output content mismatch"
    )

    _test_link_destination(command, case, source, ".jpg", label)

    case = root / f"{label}-alias-current-input"
    case.mkdir()
    source = case / "source.jpg"
    source_bytes = _tiff_with_preview(preview)
    source.write_bytes(source_bytes)
    result = _run(
        f"{label}: explicit output aliases input",
        [*command, "--no-build-info", "--force", "--out", str(source), str(source)],
        case,
        expect_success=False,
    )
    _require(result.returncode != 0, f"{label}: input alias was accepted")
    _require(source.read_bytes() == source_bytes, f"{label}: aliased input changed")

    case = root / f"{label}-alias-another-input"
    case.mkdir()
    first = case / "first.tif"
    second = case / "second.jpg"
    output_alias = Path(str(first) + ".thumb.000.jpg")
    first.write_bytes(_tiff_with_preview(preview))
    second_bytes = _tiff_with_preview(bytes((0xFF, 0xD8, 0xFF, 0xDA)))
    second.write_bytes(second_bytes)
    try:
        os.link(second, output_alias)
    except OSError:
        return
    result = _run(
        f"{label}: default preview output aliases another input",
        [*command, "--no-build-info", "--force", str(first), str(second)],
        case,
        expect_success=False,
    )
    _require(result.returncode != 0, f"{label}: preview hardlink alias was accepted")
    _require(
        second.read_bytes() == second_bytes,
        f"{label}: preview hardlink changed another input",
    )


def _test_python_console() -> None:
    from openmeta.python._console import terminal_text
    from openmeta.python.metaread import _truncate_cell

    _require(_truncate_cell("abcd", 2) == "ab", "narrow cell width")
    _require(_truncate_cell("Café", 6) == "Caf...", "escaped cell width")
    _require(_truncate_cell("Café", 7) == r"Caf\xE9", "exact cell width")
    _require(_truncate_cell("Café", 0) == r"Caf\xE9", "unlimited cell")
    text = terminal_text("first\nsecond\r\n", preserve_trailing_line_break=True)
    _require(text == r"first\nsecond\r" + "\n", "diagnostic line break")


def _source_metadump_command() -> list[str]:
    command = [sys.executable]
    if sys.flags.isolated:
        command.append("-I")
    command.extend(("-B", "-m", "openmeta.python.metadump"))
    return command


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--metadump-bin")
    parser.add_argument("--thumdump-bin")
    options = parser.parse_args()

    if bool(options.metadump_bin) != bool(options.thumdump_bin):
        parser.error("--metadump-bin and --thumdump-bin must be provided together")

    with tempfile.TemporaryDirectory(prefix="openmeta-cli-dump-paths-") as temp:
        root = Path(temp)
        if options.metadump_bin:
            metadump = [options.metadump_bin]
            thumdump = [options.thumdump_bin]
            _test_metadump(metadump, root, "cpp-metadump")
            _test_preview_tool(
                [*metadump, "--extract-preview"], root, "cpp-metadump-preview"
            )
            _test_preview_tool(thumdump, root, "cpp-thumdump")
        else:
            _test_python_console()
            _test_metadump(_source_metadump_command(), root, "python-metadump")

    print("CLI dump path protection tests passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
