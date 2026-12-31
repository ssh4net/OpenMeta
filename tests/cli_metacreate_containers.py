# SPDX-License-Identifier: Apache-2.0
"""Check carrier selection and unchanged encoded bytes without optional readers."""

import struct
import xml.etree.ElementTree as ET

from creation_native_text import itxt, png_chunk, png_image


def webp_image(extended=True):
    # Lossless 2 x 2 RGB image, channel values 0 through 11 in raster order.
    pixels = bytes.fromhex(
        "5650384c270000002f014000001fa010400014340a01044041a31040001434"
        "f31fd2dfef07b201ca546116d1ffd80100"
    )
    vp8x = b"VP8X\x0a\0\0\0\0\0\0\0\x01\0\0\x01\0\0"
    unrelated = b"FREE\x03\0\0\0abc\0"
    body = b"WEBP" + (vp8x + unrelated if extended else b"") + pixels
    return b"RIFF" + struct.pack("<I", len(body)) + body


def packet_chunks(image, png):
    offset = 8 if png else 12
    while offset < len(image):
        if png:
            length, kind = struct.unpack_from(">I4s", image, offset)
            end = offset + 12 + length
        else:
            kind, length = struct.unpack_from("<4sI", image, offset)
            end = offset + 8 + length + (length % 2)
        data = image[offset + 8:offset + 8 + length]
        if png:
            assert png_chunk(kind, data) == image[offset:end]
        assert end <= len(image)
        yield kind, data
        offset = end


def check_packets(run, work, has_expat):
    old_text = png_chunk(b"tEXt", b"Title\0Original")
    for ext, source in (("png", png_image(after=old_text)), ("webp", webp_image())):
        png = ext == "png"
        original = work / ("native." + ext)
        result = work / ("packets." + ext)
        repeat = work / ("again-packets." + ext)
        original.write_bytes(source)
        fields = ["Artist=Lee", "ExifIFD:ExposureTime=1/125"]
        if png:
            fields += ["PNG:Title=Replaced", "PNG:Title-it=Giardino"]
        if has_expat:
            fields += ["Headline=North", "Keywords=sky", "Keywords=summer"]
        kwargs = ("--preferred", *fields)
        run("--input", original, "--output", result, *kwargs)
        data = result.read_bytes()
        assert original.read_bytes() == source
        assert b"Replaced" not in data
        check = run("--input", result, "--output", repeat, *kwargs)
        assert b"created=0 " in check and repeat.read_bytes() == data
        chunks = list(packet_chunks(data, png))
        exif, = (value for code, value in chunks if code == (b"eXIf" if png else b"EXIF"))
        assert exif.startswith((b"II*\0", b"MM\0*")) and b"Lee\0" in exif
        if png:
            assert old_text in data and itxt("Title", "Giardino", "it") in data
            assert data.endswith(source[33:])
        else:
            assert struct.unpack_from("<I", data, 4)[0] == len(data) - 8
            assert chunks[0][0] == b"VP8X" and chunks[0][1][0] == (12 if has_expat else 8)
            assert source[30:42] in data and source[42:] in data
        if has_expat:
            if png:
                prefix = b"XML:com.adobe.xmp\0\0\0\0\0"
                xml, = (value[len(prefix):] for code, value in chunks
                        if code == b"iTXt" and value.startswith(prefix))
            else:
                xml, = (value for code, value in chunks if code == b"XMP ")
            root = ET.fromstring(xml)
            assert root.find(".//{http://ns.adobe.com/photoshop/1.0/}Headline").text == "North"
            subjects = root.find(".//{http://purl.org/dc/elements/1.1/}subject")
            assert [item.text for item in subjects[0]] == ["sky", "summer"]
        bad = work / ("unsupported." + ext)
        run("--input", result, "--output", bad, "IFD0:Copyright=A", "IPTC:Headline=B",
            success=False)
        assert not bad.exists()
    simple = work / "simple.webp"
    simple.write_bytes(webp_image(extended=False))
    promoted = work / "promoted.webp"
    run("--input", simple, "--output", promoted, "IFD0:Artist=Lee")
    body = promoted.read_bytes()
    assert body[12:20] == b"VP8X\x0a\0\0\0"
    assert body[20:30] == bytes([8, 0, 0, 0, 1, 0, 0, 1, 0, 0])
    assert body.endswith(simple.read_bytes()[12:])
    assert b"Lee\0" in body

    # One 11 x 5 lossy RGB frame and one translucent lossless frame.
    for flags, frame in (
        (8, "565038202c000000d001009d012a0b00050001402625a00274ba01f80003b000"
            "fee5fa3ff8ddb8c37e0bbff20b96175c46000000"),
        (24, "5650384c110000002f0a0001100750c00215b6498188e87f0000"),
    ):
        payload = bytes.fromhex(frame)
        simple.write_bytes(b"RIFF" + struct.pack("<I", len(payload) + 4) + b"WEBP" + payload)
        result = work / ("extended-" + str(flags) + ".webp")
        run("--input", simple, "--output", result, "IFD0:Artist=Lee")
        body = result.read_bytes()
        assert body[20:30] == bytes([flags, 0, 0, 0, 10, 0, 0, 4, 0, 0])
        assert body.endswith(payload)
