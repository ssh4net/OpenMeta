# SPDX-License-Identifier: Apache-2.0
"""Exercise the same BMFF file edits through native and Python metatransfer."""

from pathlib import Path
from struct import pack
import subprocess
import sys


def box(kind, data):
    return pack(">I4s", len(data) + 8, kind) + data


def full(kind, data, version=0):
    return box(kind, pack(">I", version << 24) + data)


def tiff(make):
    value = make + b"\0"
    return b"II*\0" + pack("<IHHHIII", 8, 1, 0x10F, 2, len(value), 26, 0) + value


def packet(tool):
    return (b"<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
            b"<rdf:Description xmlns:xmp='http://ns.adobe.com/xap/1.0/'"
            b" xmp:CreatorTool='" + tool + b"'/></rdf:RDF>")


def app1(data):
    return b"\xff\xe1" + pack(">H", len(data) + 2) + data


def still(brand, codec):
    # Put mdat first so that both a streamed package and an in-memory edit
    # must know which ranges to retire before they copy any media.
    header = box(b"ftyp", brand + bytes(4) + b"mif1" + brand)
    credential = box(b"jumb", box(b"jumd", bytes.fromhex(
        "6332706100110010800000aa00389b71") + b"\x03c2pa\0"))
    # A file-level C2PA box also becomes stale. An unrelated UUID survives.
    header += box(b"uuid", bytes.fromhex("d8fec3d61b0e483c92975828877ec481")
                  + bytes(4) + b"manifest\0" + bytes(8) + credential)
    header += box(b"uuid", bytes(range(16)) + b"keep-uuid")
    items = [(codec, b"", b"image-data"),
             (b"Exif", b"", bytes(4) + tiff(b"Previous camera")),
             (b"mime", b"Application/RDF+XML; charset=UTF-8\0", packet(b"Old tool")),
             (b"jumb", b"", credential)]
    media = infos = locations = links = b""
    for item_id, (kind, mime, data) in enumerate(items, 1):
        infos += full(b"infe", pack(">HH4s", item_id, 0, kind) + b"\0" + mime, 2)
        offset = len(header) + 8 + len(media)
        locations += pack(">HHHII", item_id, 0, 1, offset, len(data))
        if item_id > 1:
            links += box(b"cdsc", pack(">HHH", item_id, 1, 1))
        media += data
    count = pack(">H", len(items))
    meta = full(b"meta", full(b"pitm", b"\0\1") + full(b"iinf", count + infos)
                + full(b"iloc", b"\x44\0" + count + locations) + full(b"iref", links))
    return header + box(b"mdat", media) + meta, len(header) + 8, len(media)


def camera(capacity=4096, copies=1):
    canon = bytes.fromhex("85c0b687820f11e08111f4ce462b6a48")
    xmp = bytes.fromhex("be7acfcb97a942e89c71999491e3afac")
    header = box(b"ftyp", b"crx " + bytes(4) + b"crx ")
    header += box(b"moov", box(b"uuid", canon + box(b"CMT1", tiff(b"Canon"))))
    reservation = box(b"uuid", xmp + packet(b"Old tool").ljust(capacity)) * copies
    media = box(b"mdat", b"raw-data")
    return header + reservation + media, len(header) + 24


def main(root, command):
    root.mkdir(parents=True, exist_ok=True)
    empty = root / "empty.jpg"
    donor = root / "donor.jpg"
    empty.write_bytes(b"\xff\xd8\xff\xd9")
    donor.write_bytes(b"\xff\xd8" + app1(b"Exif\0\0" + tiff(b"Donor camera"))
                      + app1(b"http://ns.adobe.com/xap/1.0/\0" + packet(b"New tool"))
                      + b"\xff\xd9")

    def edit(fmt, target, source, *options, refused=False):
        output = root / ("output." + fmt)
        output.write_bytes(b"prior output")
        args = [*command, "--no-build-info", "--force", "--xmp-include-existing", "--target-" + fmt,
                "--source-meta", str(source), "-o", str(output), *options, str(target)]
        result = subprocess.run(args, capture_output=True, text=True)
        if bool(result.returncode) != refused:
            raise AssertionError((args, result.returncode, result.stdout, result.stderr))
        data = output.read_bytes()
        if refused:
            assert data == b"prior output"
            assert "unsupported" in (result.stdout + result.stderr).lower()
        return data

    for fmt, brand, codec in (("heif", b"heic", b"hvc1"), ("avif", b"avif", b"av01")):
        target = root / ("target." + fmt)
        original, start, size = still(brand, codec)
        target.write_bytes(original)
        assert edit(fmt, target, empty) == original
        edit(fmt, target, empty, "--omit-gps", refused=True)
        edit(fmt, target, empty, "--omit-personal", "--remove-missing", "exif",
             refused=True)
        cleared = edit(fmt, target, empty, "--omit-personal", "--remove-missing", "exif",
                       "--remove-missing", "xmp")
        changed = edit(fmt, target, donor)
        for data in (cleared, changed):
            assert data[start:start + size] == b"image-data".ljust(size, b"\0")
            assert b"Previous camera" not in data and b"Old tool" not in data
            assert b"c2pa" not in data and b"jumb" not in data
            assert b"keep-uuid" in data and b"manifest\0" not in data
        assert b"Donor camera" in changed and changed.count(b"New tool") == 1
        assert changed.lower().count(b"application/rdf+xml") == 1
        assert target.read_bytes() == original

    original, start = camera()
    target = root / "camera.cr3"
    target.write_bytes(original)
    edit("cr3", target, donor, refused=True)
    edit("cr3", target, empty, "--omit-gps", "--remove-missing", "exif", refused=True)
    changed = edit("cr3", target, donor, "--no-exif")
    assert changed[:start] == original[:start]
    assert changed[start + 4096:] == original[start + 4096:]
    assert len(changed) == len(original)
    assert b"Donor camera" not in changed and b"Old tool" not in changed
    assert changed.count(b"New tool") == 1 and b"Canon" in changed
    assert target.read_bytes() == original
    # Missing, duplicated, and undersized reservations must not cause a
    # fallback to a second metadata graph or any write to the output file.
    for copies, capacity in ((0, 4096), (2, 4096), (1, 200)):
        image, _ = camera(capacity, copies)
        target.write_bytes(image)
        edit("cr3", target, donor, "--no-exif", refused=True)
        assert target.read_bytes() == image


if __name__ == "__main__":
    main(Path(sys.argv[1]) / "bmff_edits", sys.argv[2:])
