# SPDX-License-Identifier: Apache-2.0
"""Run native and Python transfer decisions against the common privacy fixtures."""

from pathlib import Path
import struct
import subprocess
import sys


def primary_tags(data):
    # The test frames contain one TIFF header and no embedded previews.
    offset = data.index(b"II*\0")
    first = offset + struct.unpack_from("<I", data, offset + 4)[0]
    count = struct.unpack_from("<H", data, first)[0]
    fields = {}
    for i in range(count):
        tag, kind, n, value = struct.unpack_from("<HHII", data, first + 2 + i * 12)
        assert tag not in fields
        fields[tag] = kind, n, value
    return fields


def check(root, command):
    def edit(source, *args, refuse=False):
        dest = root / ("out" + source.suffix)
        dest.write_bytes(b"original")
        fmt = "jpeg" if source.suffix == ".jpg" else source.suffix[1:]
        result = subprocess.run(
            [*command, "--no-build-info", "--force", "--target-" + fmt, str(source),
             "--source-meta", str(source), "--output", str(dest), *args],
            capture_output=True, text=True, check=False,
        )
        data = dest.read_bytes()
        log = result.stdout + result.stderr
        if refuse:
            assert result.returncode != 0 and "property_loss" in log, log
            assert data == b"original"
        else:
            assert result.returncode == 0, log
        return data

    for ext in ("jpg", "png", "webp"):
        source = root / ("oriented." + ext)
        for orientation, options in ((6, ()), (3, ("--target-orientation", "3"))):
            output = edit(source, "--omit-personal", *options)
            fields = primary_tags(output)
            assert fields.get(0x0112) == (3, 1, orientation), (ext, fields)
            assert 0x013B not in fields and b"Target Artist" not in output

    source = root / "private.jpg"
    no_details = ("--max-omission-details", "0")
    retained = edit(source, "--loss-policy", "preserve", *no_details)
    assert primary_tags(retained)[0xDEAD] == (3, 1, 42)
    assert retained == edit(source, "--loss-policy", "report")
    edit(source, "--loss-policy", "strict", *no_details, refuse=True)
    edit(source, "--loss-policy", "preserve", "--no-exif", *no_details, refuse=True)


if __name__ == "__main__":
    check(Path(sys.argv[1]), sys.argv[2:])
