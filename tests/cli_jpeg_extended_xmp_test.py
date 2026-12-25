# SPDX-License-Identifier: Apache-2.0
"""Exercise metatransfer's opt-in size bound using disposable files."""

import hashlib
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

MAIN = b"http://ns.adobe.com/xap/1.0/\0"
EXT = b"http://ns.adobe.com/xmp/extension/\0"
JPEG = bytes.fromhex("ffd8 fffe 0006 6b656570 ffd9")
VALUE = "custom label " + "a" * 141000
URI = "urn:studio:render"
LIMIT = "--jpeg-extended-xmp-max-bytes"


def verify(data):
    assert data.startswith(JPEG[:-2]) and data.endswith(JPEG[-2:])
    packets = []
    pos = len(JPEG) - 2
    while data[pos : pos + 2] == b"\xff\xe1":
        size = int.from_bytes(data[pos + 2 : pos + 4], "big")
        assert 2 < size <= 65535
        packets.append(data[pos + 4 : pos + size + 2])
        pos += size + 2
    assert data[pos:] == JPEG[-2:] and len(packets) == 4
    assert packets[0].startswith(MAIN)
    main = ET.fromstring(packets[0][len(MAIN) :])
    guid = main.findtext(".//{http://ns.adobe.com/xmp/note/}HasExtendedXMP")
    declared = sum(len(packet) - 75 for packet in packets[1:])
    payload = bytearray()
    for chunk in packets[1:]:
        assert chunk.startswith(EXT + guid.encode("ascii"))
        length, offset = struct.unpack_from(">II", chunk, 67)
        assert offset == len(payload) and length == declared
        payload.extend(chunk[75:])
    assert len(payload) == declared
    assert hashlib.md5(payload, usedforsecurity=False).hexdigest().upper() == guid
    assert b"<studio:Detail>" in payload
    assert ET.fromstring(payload).findtext(".//{" + URI + "}Detail") == VALUE


def check(binary, directory):
    source = directory / "source.xmp"
    target = directory / "target.jpg"
    output = directory / "output.jpg"
    packet = (
        '<x:xmpmeta xmlns:x="adobe:ns:meta/">'
        '<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
        f'<rdf:Description rdf:about="" xmlns:s="{URI}">'
        f"<s:Detail>{VALUE}</s:Detail></rdf:Description></rdf:RDF></x:xmpmeta>"
    ).encode()
    source.write_bytes(packet)
    target.write_bytes(JPEG)
    command = [
        binary,
        "--no-build-info",
        "--target-jpeg",
        str(target),
        "--output",
        str(output),
        "--xmp-include-existing",
        "--xmp-existing-namespace-policy",
        "preserve_custom",
        "--xmp-prefix",
        "studio=" + URI,
    ]

    def run(flags, success=False):
        result = subprocess.run(
            [*command, *flags, str(source)], check=False, capture_output=True
        )
        assert 0 <= result.returncode and (result.returncode == 0) == success, (
            flags,
            result.stdout[:1000],
            result.stderr[:1000],
        )
        assert output.exists() == success
        assert source.read_bytes() == packet and target.read_bytes() == JPEG

    for invalid in ("-1", "0", "67x", "67108865", "4294967296"):
        run([LIMIT, invalid])
    info = subprocess.run([binary, "--version"], check=True, capture_output=True)
    if b"expat" in info.stdout + info.stderr:
        run([])
        run([LIMIT, "120000"])
        run([LIMIT, "200000", "--lossless"])
        run([LIMIT, "200000"], success=True)
        verify(output.read_bytes())


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("Enable assertions.")
    with tempfile.TemporaryDirectory() as work:
        check(sys.argv[1], Path(work))
