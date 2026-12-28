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


def gray_frame(bright):
    # One grayscale block, a unit quantization table and two one-symbol
    # Huffman tables. The two frames have the same size and different DCs.
    codes = b"\x01" + bytes(15)
    tables = bytes([0]) + codes + bytes([6 if bright else 0, 16]) + codes + bytes([0])
    return (
        bytes.fromhex("ffd8 ffdb 0043 00") + bytes([1]) * 64
        + bytes.fromhex("ffc0 000b 08 0002 0003 01 01 11 00 ffc4 0026") + tables
        + bytes.fromhex("ffda 0008 01 01 00 00 3f 00")
        + bytes([0x40 if bright else 0x3F, 0xFF, 0xD9])
    )


def check_structured(executable, directory):
    rdf = "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
    mwg = "http://www.metadataworkinggroup.com/schemas/regions/"
    container = "http://ns.google.com/photos/1.0/container/"
    original, other = gray_frame(False), gray_frame(True)
    packet = (
        f'<rdf:RDF xmlns:rdf="{rdf}" xmlns:m="{mwg}" xmlns:s="{URI}" '
        f'xmlns:c="{container}" xmlns:i="{container}item/" '
        'xmlns:d="http://ns.adobe.com/xap/1.0/sType/Dimensions#">'
        '<rdf:Description><m:Regions rdf:parseType="Resource">'
        '<m:AppliedToDimensions d:w="3.0" d:h="2" d:unit="pixel"/>'
        '<m:RegionList><rdf:Bag><rdf:li rdf:parseType="Resource">'
        '<m:Name>face</m:Name></rdf:li></rdf:Bag></m:RegionList></m:Regions>'
        '<c:Directory><rdf:Seq><rdf:li rdf:parseType="Resource">'
        '<c:Item i:Semantic="Primary" i:Mime="image/jpeg" i:Padding="2"/>'
        '</rdf:li><rdf:li rdf:parseType="Resource"><c:Item i:Mime="image/jpeg" '
        f'i:Semantic="Depth" i:Length="{len(other)}"/></rdf:li></rdf:Seq></c:Directory>'
        '<s:Layers><rdf:Seq><rdf:li rdf:parseType="Resource">'
        '<s:Name> pass </s:Name></rdf:li></rdf:Seq></s:Layers>'
        '</rdf:Description></rdf:RDF>'
    ).encode()
    payload = MAIN + packet
    segment = b"\xff\xe1" + struct.pack(">H", len(payload) + 2) + payload
    auxiliary = bytes(2) + other
    donor = original[:2] + segment + original[2:] + auxiliary
    source = directory / "original.jpg"
    target = directory / "other.jpg"
    output = directory / "edited.jpg"
    target.write_bytes(other)
    retain = "--xmp-image-data-unchanged"
    command = [
        *executable, "--no-build-info", "--no-exif", "--no-iptc", "--no-icc",
        "--preserve-custom-xmp-structures", "--xmp-include-existing",
        "--xmp-existing-namespace-policy", "preserve_custom",
        "--force", "--output", str(output),
    ]
    for data, dest, flags, accepted in (
        (donor, target, [], True),
        (donor, source, [retain], True),
        (donor.replace(b'd:w="3.0"', b" " * 9), source, [retain], True),
        (donor.replace(b'd:h="2"', b" " * 7), source, [retain], True),
        (donor, target, [retain], False),
        (donor, source, [retain, "--xmp-include-existing-sidecar"], False),
        (donor, source, [retain, "--target-orientation", "3"], False),
        (donor.replace(b'd:w="3.0"', b'd:w="4.0"'), source, [retain], False),
        (donor[:-1], source, [retain], False),
        (donor.replace(b'i:Padding="2"', b'i:Padding="x"'), source, [retain], False),
    ):
        source.write_bytes(data)
        output.write_bytes(b"previous output")
        result = subprocess.run(
            [*command, "--target-jpeg", str(dest), *flags, str(source)],
            capture_output=True, check=False,
        )
        assert 0 <= result.returncode and (result.returncode == 0) == accepted, (
            flags, result.stdout[:1000], result.stderr[:1000],
        )
        assert source.read_bytes() == data and target.read_bytes() == other
        edited = output.read_bytes()
        if not accepted:
            assert edited == b"previous output"
            continue
        pos = edited.index(MAIN)
        end = pos - 2 + int.from_bytes(edited[pos - 2:pos], "big")
        assert edited[pos - 4:pos - 2] == b"\xff\xe1"
        assert edited[:pos - 4] + edited[end:] == (
            original + auxiliary if dest == source else other
        )
        xml = ET.fromstring(edited[pos + len(MAIN):end])
        ns = {"m": mwg, "s": URI, "rdf": rdf, "c": container}
        assert xml.findtext(".//s:Layers/rdf:Seq/rdf:li/s:Name", namespaces=ns) == " pass "
        if dest == source:
            assert xml.findtext(".//m:RegionList/rdf:Bag/rdf:li/m:Name", namespaces=ns) == "face"
            assert len(xml.findall(".//c:Directory/rdf:Seq/rdf:li", ns)) == 2
        else:
            assert xml.find(".//m:Regions", ns) is None
            assert xml.find(".//c:Directory", ns) is None


def check(executable, directory, has_expat):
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
        *executable,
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
    if has_expat:
        run([LIMIT, "200000", "--xmp-prefix", "other=" + URI])
        run([LIMIT, "200000", "--xmp-prefix", "studio=urn:other:render"])
        run([])
        run([LIMIT, "120000"])
        run([LIMIT, "200000", "--lossless"])
        run([LIMIT, "200000"], success=True)
        verify(output.read_bytes())
        check_structured(executable, directory)


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("Enable assertions.")
    with tempfile.TemporaryDirectory() as work:
        command = [sys.argv[1]]
        info = subprocess.run([*command, "--version"], check=True, capture_output=True)
        check(command, Path(work), b"expat" in info.stdout + info.stderr)
