# SPDX-License-Identifier: Apache-2.0
"""Check the installed-style command interface without requiring ExifTool or Pillow."""

from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

from cli_jpeg_extended_xmp_test import gray_frame
from cli_metacreate_catalog import check_catalog
from cli_metacreate_containers import check_packets
from creation_documents import check_documents
from cli_metacreate_structures import check_custom_arguments, custom_arguments, structured_fields
from creation_native_text import itxt, jpeg_comment, png_chunk, png_image


def tiff_frame():
    # One uncompressed 2-by-2 single-channel strip.
    fields = [
        (0x100, 4, 2), (0x101, 4, 2), (0x102, 3, 8), (0x103, 3, 1),
        (0x106, 3, 1), (0x111, 4, 134), (0x115, 3, 1), (0x116, 4, 2),
        (0x117, 4, 4), (0x11C, 3, 1),
    ]
    frame = b"II*\0\x08\0\0\0" + struct.pack("<H", len(fields))
    for tag, kind, value in fields:
        frame += struct.pack("<HHII", tag, kind, 1, value)
    return frame + bytes(4) + b"\x13\x25\x87\xfe"


def strip(data):
    offset = struct.unpack_from("<I", data, 4)[0]
    count = struct.unpack_from("<H", data, offset)[0]
    tags = {}
    for n in range(count):
        tag, kind, length, value = struct.unpack_from("<HHII", data, offset + 2 + n * 12)
        assert tag not in tags
        tags[tag] = kind, length, value
    start, size = tags[0x111][2], tags[0x117][2]
    assert tags[0x102][2] == 8 and tags[0x103][2] == 1
    return data[start:start + size]


def check_templates(run, work):
    # SourceFile labels are selectors. Neither filename exists in the work directory.
    (work / "labels.json").write_text(
        '[{"SourceFile":"other.jpg","JPEG:Comment":"ignored"},'
        '{"SourceFile":"ref.jpg","JPEG:Comment":["Photo","Café"]}]',
        encoding="utf-8",
    )
    selected = ("--json", "labels.json", "--source-file", "ref.jpg")
    original = gray_frame(False)
    (work / "plain.jpg").write_bytes(original)
    comments = b"".join(jpeg_comment(text) for text in ("Photo", "Café", "Print"))
    run("--format", "jpeg-com", "--output", "labels.com", "JPEG:Comment=Print", *selected)
    assert (work / "labels.com").read_bytes() == comments
    run("--input", "plain.jpg", "--output", "labels.jpg", *selected, "JPEG:Comment=Print")
    assert (work / "labels.jpg").read_bytes() == original[:2] + comments + original[2:]
    assert (work / "plain.jpg").read_bytes() == original
    assert not (work / "ref.jpg").exists()

    source = work / "写真 原本.jpg"
    source.write_bytes(original)
    target = work / "写真 出力.jpg"
    text = "Eröffnung 朝 🌊"
    run("--input", source, "--edit", "add", "--output", target, f"JPEG:Comment={text}")
    assert target.read_bytes() == original[:2] + jpeg_comment(text) + original[2:]
    assert source.read_bytes() == original

    (work / "inventory.csv").write_bytes(
        'SourceFile,PNG:Title,PNG:Title-fr,PNG:Comment\r\n'
        'other.png,Other,,\r\n'
        'ref.png,Wrong,Été,"Clouds, rain"\r\n'.encode()
    )
    before = png_chunk(b"tEXt", b"Title\0Existing")
    (work / "source.png").write_bytes(png_image(after=before))
    fields = ("--csv", "inventory.csv", "--source-file", "ref.png")
    report = run("--input", "source.png", "--output", "created.png", *fields)
    assert report.strip() == b"created=3 preserved=1 rejected=0"
    expected = png_image(itxt("Title", "Été", "fr") + itxt("Comment", "Clouds, rain"), before)
    assert (work / "created.png").read_bytes() == expected
    run("--input", "created.png", "--output", "again.png", *fields)
    assert (work / "again.png").read_bytes() == expected
    (work / "pairs.csv").write_bytes(
        b'name,value\r\nIPTC:Keywords,"sky, blue"\r\nIPTC:Keywords,sun\r\n'
    )
    run("--format", "iptc", "--csv", "pairs.csv", "--output", "pairs.iim")
    run("--format", "iptc", "--output", "direct.iim",
        "IPTC:Keywords=sky, blue", "IPTC:Keywords=sun")
    assert (work / "pairs.iim").read_bytes() == (work / "direct.iim").read_bytes()

    (work / "trailing.json").write_bytes(b'{"IFD0:Make":"Camera"}!')
    failures = [
        ("--format", "exif", "--json", "trailing.json"),
        ("--format", "jpeg-com", "--json", "labels.json"),
        ("--format", "jpeg-com", "--json", "labels.json", "--source-file", "absent"),
        ("--format", "jpeg-com", "--source-file", "ref.jpg", "JPEG:Comment=A"),
        ("--format", "jpeg-com", *selected, "--csv", "pairs.csv"),
        ("--format", "jpeg-com", "--json", "missing.json"),
        ("--format", "png-text", *fields, "PNG:Title=Conflict"),
        ("--input", "source.png", *fields, "--synchronize"),
        ("--input", "source.png", *fields, "IPTC:By-line=A"),
        ("--input", "plain.jpg", "PNG:Comment=B"),
        ("--format", "png-text", "PNG:ModDate=2026-02-29"),
        ("--format", "png-text", "PNG:URL=relative/path"),
        ("--format", "png-text", "PNG:ModifyDate=2026-12-31T00:00:00Z"),
    ]
    for args in failures:
        run("--output", "invalid", *args, success=False)
        assert not (work / "invalid").exists()
    assert b"byte 22" in run("--output", "invalid", *failures[0], success=False)
    assert b"field 3" in run("--output", "invalid", *failures[6], success=False)
    old = (work / "labels.json").read_bytes()
    run("--format", "jpeg-com", "--output", "labels.json", *selected, success=False)
    assert (work / "labels.json").read_bytes() == old


def check_exv(run, work):
    template = work / "mixed.json"
    template.write_bytes(b'{"Artist":"A. Lee","IPTC:Keywords":["sky","blue"],'
                         b'"XMP-dc:Title":"Afternoon","JPEG:Comment":["A","B"]}')
    arguments = ("--format", "exv", "--preferred", "--json", template)
    target = work / "metadata.exv"
    report = run(*arguments, "--output", target)
    assert report.strip() == b"created=6 preserved=0 rejected=0"
    data = target.read_bytes()
    assert data.startswith(b"\xff\x01Exiv2") and data.endswith(b"\xff\xd9")
    offset, payloads = 7, {}
    while offset < len(data) - 2:
        assert data[offset] == 0xFF
        marker = data[offset + 1]
        length, = struct.unpack_from(">H", data, offset + 2)
        end = offset + 2 + length
        assert 2 <= length and end <= len(data) - 2
        payloads.setdefault(marker, []).append(data[offset + 4:end])
        offset = end
    assert offset == len(data) - 2 and set(payloads) == {0xE1, 0xED, 0xFE}
    assert payloads[0xFE] == [b"A", b"B"]
    assert len(payloads[0xE1]) == 2
    exif, = (b for b in payloads[0xE1] if b.startswith(b"Exif\0\0"))
    assert b"A. Lee\0" in exif
    xml, = (b for b in payloads[0xE1] if b.startswith(b"http://ns.adobe.com/xap/1.0/\0"))
    assert "Afternoon" in list(ET.fromstring(xml.split(b"\0", 1)[1]).itertext())
    irb, = payloads[0xED]
    assert irb.startswith(b"Photoshop 3.0\08BIM\x04\x04")
    assert b"\x1c\x02\x19\0\x03sky\x1c\x02\x19\0\x04blue" in irb
    run(*arguments, "--output", target, success=False)
    assert target.read_bytes() == data
    run(*arguments, "--output", "bad.exv", "PNG:Title=wrong", success=False)
    assert not (work / "bad.exv").exists()
    run("--format", "exv", "--synchronize", "--output", "sync.exv", "IFD0:Artist=Pat")
    synced = (work / "sync.exv").read_bytes()
    assert b"Exif\0\0" in synced and b"Photoshop 3.0\0" in synced and b"dc:creator" in synced


def check_named_edits(run, work):
    def edit_counts(report):
        fields = dict(part.split(b"=", 1) for part in report.strip().split())
        assert set(fields) == {b"added", b"removed"}
        return {name: int(value) for name, value in fields.items()}

    source = work / "named-edit-source.jpg"
    source.write_bytes(gray_frame(False))
    added = work / "named-edit-added.jpg"
    report = run(
        "--input", source,
        "IFD0:Artist=First Author",
        "--output", added,
        "IPTC:Keywords=sky",
        "--edit", "add",
        "IPTC:Keywords=blue",
    )
    counts = edit_counts(report)
    assert counts[b"added"] > 0 and counts[b"removed"] == 0
    assert b"First Author" in added.read_bytes()
    assert b"sky" in added.read_bytes() and b"blue" in added.read_bytes()

    conflict = work / "named-edit-conflict.jpg"
    error = run(
        "--edit", "add", "--input", added, "--output", conflict,
        "IFD0:Artist=Second Author", success=False
    )
    assert b"already_exists" in error and b"field 0" in error
    assert not conflict.exists()

    replaced = work / "named-edit-replaced.jpg"
    report = run(
        "--input", added, "--output", replaced, "--edit", "replace",
        "IFD0:Artist=Second Author", "IPTC:Keywords=green"
    )
    counts = edit_counts(report)
    assert counts[b"added"] > 0 and counts[b"removed"] > 0
    assert b"Second Author" in replaced.read_bytes()
    assert b"green" in replaced.read_bytes()

    appended = work / "named-edit-appended.jpg"
    report = run(
        "--edit", "append", "--input", replaced, "--output", appended,
        "IPTC:Keywords=gold"
    )
    counts = edit_counts(report)
    assert counts[b"added"] > 0 and counts[b"removed"] == 0
    assert b"green" in appended.read_bytes() and b"gold" in appended.read_bytes()

    removed = work / "named-edit-removed.jpg"
    report = run(
        "--input", appended, "--output", removed, "--edit", "remove",
        "IPTC:Keywords", "IFD0:Artist"
    )
    counts = edit_counts(report)
    assert counts[b"added"] == 0 and counts[b"removed"] > 0
    removed_bytes = removed.read_bytes()
    assert b"Second Author" not in removed_bytes
    assert b"green" not in removed_bytes and b"gold" not in removed_bytes

    protected = work / "named-edit-protected.jpg"
    protected.write_bytes(b"keep this output")
    error = run(
        "--input", added, "--output", protected, "--edit", "replace",
        "IFD0:Artist=Third Author", success=False
    )
    assert b"output already exists" in error
    assert protected.read_bytes() == b"keep this output"

    for args in (
        ("--input", source, "--output", "invalid-remove", "--edit", "remove",
         "IFD0:Artist=not-bare"),
        ("--input", source, "--output", "invalid-remove", "--edit", "remove",
         "--json", "labels.json", "IFD0:Artist"),
        ("--input", source, "--output", "invalid-mode", "--edit", "merge",
         "IFD0:Artist=Name"),
    ):
        run(*args, success=False)
        assert not (work / "invalid-remove").exists()
        assert not (work / "invalid-mode").exists()
    run("--output", "invalid-no-input", "--edit", "add", "IFD0:Artist=Name",
        success=False)
    assert not (work / "invalid-no-input").exists()
    run("--input", "--edit", "add", "--output", "invalid-input-value",
        "IFD0:Artist=Name", success=False)
    assert not (work / "invalid-input-value").exists()


def check(executable, work, has_expat):
    def run(*args, success=True):
        proc = subprocess.run([executable, *args], cwd=work, capture_output=True)
        assert (proc.returncode == 0) == success, (args, proc.stdout, proc.stderr)
        return proc.stdout if success else proc.stderr

    catalog = check_catalog(run, work)
    check_custom_arguments(run, work)
    check_templates(run, work)
    check_exv(run, work)
    check_named_edits(run, work)
    check_packets(run, work, has_expat)
    check_documents(run, work, has_expat)

    tags = run("--list")
    assert b"ExifIFD:ISO" in tags and b"XMP-dc:Subject" in tags
    assert b"StripOffsets" not in tags and b"IFD0:Compression" not in tags
    run("--format", "exif", "--output", "camera.exif", "IFD0:Artist=Sample",
        "-ExifIFD:WhiteBalance=Manual", "ExifIFD:ExposureTime=1/250")
    data = (work / "camera.exif").read_bytes()
    assert data.startswith((b"II*\0", b"MM\0*")) and b"Sample" in data
    run("--format", "xmp", "--output", "side.xmp", "XMP-dc:Title=Day",
        "XMP-dc:Title-fr=Jour", "XMP-dc:Creator=A", "XMP-dc:Creator=B",
        "XMP-iptcExt:PersonInImage=Pat", "XMP-iptcExt:PersonInImage=Alex")
    root = ET.parse(work / "side.xmp")
    people = root.find(".//{http://iptc.org/std/Iptc4xmpExt/2008-02-29/}PersonInImage")
    assert people is not None
    bag, = people
    assert bag.tag == "{http://www.w3.org/1999/02/22-rdf-syntax-ns#}Bag"
    assert [node.text for node in bag] == ["Pat", "Alex"]
    items = [node.text for node in root.iter() if node.tag.endswith("}li")]
    assert "Jour" in items and "Day" in items and items.index("A") < items.index("B")
    run("--format", "iptc", "--output", "field.iim", "IPTC:Keywords=a", "IPTC:Keywords=b")
    assert (work / "field.iim").read_bytes() == bytes.fromhex("1c02190001611c0219000162")
    assert b"field 1" in run("--format", "exif", "--output", "bad",
                            "IFD0:Artist=A", "ExifIFD:ExposureTime=1/0", success=False)
    run("--format", "xmp", "--output", "bad", "IFD0:Model=Camera", success=False)
    assert not (work / "bad").exists()
    run("--format", "exif", "--output", "camera.exif", "IFD0:Artist=Changed",
        success=False)
    assert (work / "camera.exif").read_bytes() == data

    for extension, original in (("jpg", gray_frame(True)), ("tif", tiff_frame())):
        source = work / ("source." + extension)
        source.write_bytes(original)
        first = work / ("first." + extension)
        second = work / ("second." + extension)
        repeat = work / ("repeat." + extension)
        fields = ["Artist=Original Artist", "Headline=My Headline"]
        if has_expat:
            fields += ["Title=My Title"]
        run("--preferred", "--input", source, "--output", first, *fields)
        run("--preferred", "--input", first, "--output", second,
            "Artist=New Artist", "Credit=New Credit")
        changed = second.read_bytes()
        assert source.read_bytes() == original
        assert b"Original Artist" in changed and b"New Artist" not in changed
        assert b"My Headline" in changed and b"New Credit" in changed
        if has_expat:
            assert b"My Title" in changed
        if extension == "jpg":
            assert changed[changed.index(b"\xff\xda"):] == original[original.index(b"\xff\xda"):]
        else:
            assert strip(changed) == strip(original)
        report = run("--preferred", "--input", second, "--output", repeat, *fields)
        assert b"created=0 " in report and repeat.read_bytes() == changed
        if has_expat:
            complete = work / ("complete." + extension)
            replay = work / ("replay." + extension)
            width = 3 if extension == "jpg" else 2
            all_fields = [name + "=" + value for name, value in catalog + structured_fields(width)]
            all_fields += custom_arguments()
            run("--input", source, "--output", complete, *all_fields)
            report = run("--input", complete, "--output", replay, *all_fields)
            assert b"created=0 " in report and b"rejected=0" in report
            assert complete.read_bytes() == replay.read_bytes()
            # The existing list has one creator. Its second slot is protected.
            withheld = work / ("withheld." + extension)
            report = run("--input", complete, "--output", withheld,
                         "XMP-dc:Creator=Different", "XMP-dc:Creator=Extra")
            assert report.strip() == b"created=0 preserved=1 rejected=1"
            assert withheld.read_bytes() == complete.read_bytes()
            wrong = [key + "=" + value for key, value in structured_fields(width + 1)]
            run("--input", source, "--output", "bad", "IFD0:Artist=New", *wrong, success=False)
            assert not (work / "bad").exists() and source.read_bytes() == original
            synchronized = work / ("synchronized." + extension)
            rejected = work / ("conflict." + extension)
            args = ("--synchronize", "--preferred", "--input", first)
            run(*args, "--output", rejected, "IFD0:Artist=Other", success=False)
            assert not rejected.exists()
            run(*args, "--output", rejected, "IPTC:City=Rome",
                "XMP-photoshop:City=Paris", success=False)
            assert not rejected.exists()
            shared = ("Artist=Original Artist", "City=Rome", "XMP-xmp:CreateDate=2024-01-02T00:01:02Z")
            run(*args, "--output", synchronized, *shared)
            packet = synchronized.read_bytes()
            assert b"<dc:creator>" in packet and b"<photoshop:City>Rome" in packet
            assert b"\x1c\x02\x5a\x00\x04Rome" in packet
            run("--synchronize", "--preferred", "--input", synchronized,
                "--output", rejected, *shared)
            assert rejected.read_bytes() == packet
        run("--input", source, "--output", source, "IFD0:Make=Demo", success=False)
        assert source.read_bytes() == original
        run("--input", source, "--output", "bad", "IFD0:Artist=A",
            "IFD0:Compression=6", success=False)
        assert not (work / "bad").exists()


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("Enable assertions.")
    generator = Path(__file__).resolve().parents[1] / "registry/tools/generate_named_creation.py"
    subprocess.run([sys.executable, "-B", str(generator), "--check"], check=True)
    with tempfile.TemporaryDirectory() as directory:
        check(str(Path(sys.argv[1]).resolve()), Path(directory), sys.argv[2] == "1")
