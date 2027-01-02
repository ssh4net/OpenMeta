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


def check_native_sidecar_loss(root, command):
    # Only the native CLI exposes the BMP and Netpbm switches.
    assignments = [(90, b"Oslo"), (65, b"Editor"), (70, b"build-17"), (118, b"News desk")]
    iim = b"".join(struct.pack(">BBBH", 28, 2, tag, len(value)) + value
                   for tag, value in assignments)
    app = b"Photoshop 3.0\0"
    app += b"8BIM\4\4\0\0" + struct.pack(">I", len(iim)) + iim + bytes(len(iim) % 2)
    donor = root / "native-iim.jpg"
    donor.write_bytes(b"\xff\xd8\xff\xed" + struct.pack(">H", len(app) + 2) + app + b"\xff\xd9")
    bmp = (struct.pack("<2sIHHI", b"BM", 58, 0, 0, 54)
           + struct.pack("<IiiHHIIiiII", 40, 1, 1, 1, 24, 0, 4, 0, 0, 0, 0) + bytes(4))
    for fmt, filename, data in (("netpbm", "print.ppm", b"P6\n1 1\n255\nabc"),
                                ("bmp", "proof.bmp", bmp)):
        image = root / filename
        image.write_bytes(data)
        target = image.with_suffix(".xmp")
        base = [*command, "--no-build-info", "--force", "--source-meta", str(donor),
                "--target-" + fmt, str(image), "--loss-policy"]
        result = subprocess.run([*base, "report"], capture_output=True, text=True)
        assert result.returncode == 0, (result.stdout, result.stderr)
        assert "projection: omitted=3 " in result.stdout, result.stdout
        for tag, value in assignments[1:]:
            assert f"key=iptc/2/{tag}" in result.stdout
            assert value not in target.read_bytes()
        assert b"Oslo" in target.read_bytes() and image.read_bytes() == data
        target.write_bytes(b"previous sidecar")
        failed = subprocess.run([*base, "preserve", "--max-omission-details", "0"],
                                capture_output=True, text=True)
        assert failed.returncode != 0, failed.stdout
        assert "projection: omitted=3 " in failed.stdout and "truncated=yes" in failed.stdout
        assert "  omission:" not in failed.stdout
        assert image.read_bytes() == data and target.read_bytes() == b"previous sidecar"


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
    if len(sys.argv[2:]) == 1:
        check_native_sidecar_loss(Path(sys.argv[1]), sys.argv[2:])
