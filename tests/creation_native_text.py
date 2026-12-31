# SPDX-License-Identifier: Apache-2.0
"""Reference bytes for native text creation tests, independent of OpenMeta."""

import struct
import zlib


def png_chunk(kind, payload):
    data = kind + payload
    return struct.pack(">I", len(payload)) + data + struct.pack(">I", zlib.crc32(data))


def png_image(before=b"", after=b""):
    header = struct.pack(">IIBBBBB", 2, 1, 8, 0, 0, 0, 0)
    return (
        b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header)
        + before + png_chunk(b"IDAT", zlib.compress(b"\0\x37\xbd"))
        + after + png_chunk(b"IEND", b"")
    )


def itxt(keyword, value, language=""):
    payload = (
        keyword.encode("latin-1") + b"\0\0\0" + language.encode("ascii")
        + b"\0\0" + value.encode()
    )
    return png_chunk(b"iTXt", payload)


def jpeg_comment(value):
    payload = value.encode()
    return b"\xff\xfe" + struct.pack(">H", len(payload) + 2) + payload
