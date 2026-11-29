from pathlib import Path
import struct
import sys


def jpeg_frame(width, height):
    components = bytes((1, 0x11, 0, 2, 0x11, 0, 3, 0x11, 0))
    frame = struct.pack(">BHHB", 8, height, width, 3) + components
    return b"\xff\xd8\xff\xc0" + struct.pack(">H", len(frame) + 2) + frame + b"\xff\xd9"


def tiff_image(width, height):
    pixel_count = width * height * 3
    array_offset = 8 + 2 + 11 * 12 + 4
    pixel_offset = array_offset + 12
    entries = (
        (256, 4, 1, width),
        (257, 4, 1, height),
        (258, 3, 3, array_offset),
        (259, 3, 1, 1),
        (262, 3, 1, 2),
        (273, 4, 1, pixel_offset),
        (277, 3, 1, 3),
        (278, 4, 1, height),
        (279, 4, 1, pixel_count),
        (284, 3, 1, 1),
        (339, 3, 3, array_offset + 6),
    )
    directory = b"".join(struct.pack("<HHII", *entry) for entry in entries)
    return (b"II" + struct.pack("<HIH", 42, 8, len(entries)) + directory
            + struct.pack("<I6H", 0, 8, 8, 8, 1, 1, 1) + bytes(pixel_count))


for name in sys.argv[1:]:
    output = Path(name)
    if output.suffix == ".jpg":
        output.write_bytes(jpeg_frame(320, 240))
    elif output.suffix == ".tif":
        output.write_bytes(tiff_image(320, 240))
    else:
        raise ValueError(f"Unsupported raster fixture: {name}")
