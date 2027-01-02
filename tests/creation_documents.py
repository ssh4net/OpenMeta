# SPDX-License-Identifier: Apache-2.0
"""Synthetic still documents with independently inspectable image data."""

import struct
import xml.etree.ElementTree as ET


EXIF_UUID = bytes.fromhex("4a706754696666457869662d3e4a5032")
XMP_UUID = bytes.fromhex("be7acfcb97a942e89c71999491e3afac")
GEO_UUID = bytes.fromhex("b14bf8bd083d4b43a5ae8cd7d5a6ce03")


def jp2_image():
    # Reversible 2 x 2 RGB. Generate sample i as (53 * i + 19) % 256.
    image = bytes.fromhex(
        "0000000c6a5020200d0a870a00000014667479706a703220000000006a703220"
        "0000002d6a703268000000166968647200000002000000020003070700000000"
        "000f636f6c7201000000000010000000906a703263ff4fff51002f0000000000"
        "0200000002000000000000000000000002000000020000000000000000000307"
        "0101070101070101ff52000c00000001000104040001ff5c00074040484850ff"
        "90000a00000000003c0001ff93c0741003c1f20106c3e704057fcfc00a1f501"
        "0042f008fc1f3818fb40a7e602000073f07c7da050fa80808bf008fffd9"
    )
    extra = b'<gml:Point xmlns:gml="http://www.opengis.net/gml"/>'
    return image[:77] + struct.pack(">I4s", len(extra) + 8, b"xml ") + extra + image[77:]


def geojp2_image(extended=False):
    # A GeoTIFF with its own Artist and one raster-type key. These belong
    # to the embedded map, independent of the photographic EXIF UUID.
    tiff = (b"II*\0" + struct.pack("<IH", 8, 2)
            + struct.pack("<HHI4s", 0x013B, 2, 4, b"Map\0")
            + struct.pack("<HHII", 0x87AF, 3, 8, 38)
            + struct.pack("<I8H", 0, 1, 1, 0, 1, 1025, 0, 1, 1))
    payload = GEO_UUID + tiff
    header = (struct.pack(">I4sQ", 1, b"uuid", 16 + len(payload)) if extended
              else struct.pack(">I4s", 8 + len(payload), b"uuid"))
    image = jp2_image()
    return image[:77] + header + payload + image[77:]


def jp2_boxes(data):
    offset = 0
    while offset < len(data):
        length, kind = struct.unpack_from(">I4s", data, offset)
        head = 8
        if length == 1:
            length, = struct.unpack_from(">Q", data, offset + 8)
            head = 16
        elif not length:
            length = len(data) - offset
        assert head <= length <= len(data) - offset
        yield kind, data[offset + head:offset + length], data[offset:offset + length]
        offset += length


def psd_image(width=2, height=2, extra=b""):
    header = b"8BPS" + struct.pack(">H6xHIIHH", 1, 3, height, width, 8, 3)
    # Private image resource with a Pascal name and an odd payload.
    resources = b"8BIM\x0b\xb8\003ABC" + struct.pack(">I", 3) + b"one\0" + extra
    pixels = bytes((53 * i + 19) % 256 for i in range(width * height * 3))
    planes = b"".join(pixels[i::3] for i in range(3))
    return header + bytes(4) + struct.pack(">I", len(resources)) + resources + bytes(6) + planes


def psd_sections(data):
    assert data[:6] == b"8BPS\0\1"
    color_len, = struct.unpack_from(">I", data, 26)
    size_at = 30 + color_len
    size, = struct.unpack_from(">I", data, size_at)
    start = size_at + 4
    end = start + size
    assert end <= len(data)
    resources = []
    while start < end and data[start:start + 4] == b"8BIM":
        resource_id, length = struct.unpack_from(">HB", data, start + 4)
        payload = start + 6 + ((length + 2) & ~1) + 4
        n, = struct.unpack_from(">I", data, payload - 4)
        stop = payload + n + (n % 2)
        assert stop <= end
        resources.append((resource_id, data[payload:payload + n], data[start:stop]))
        start = stop
    assert not data[start:end].strip(b"\0")
    return data[:size_at], resources, data[start:end], data[end:]


def check_documents(run, work, has_expat):
    for ext, source in (("jp2", jp2_image()), ("psd", psd_image())):
        original = work / ("original." + ext)
        output = work / ("updated." + ext)
        replay = work / ("replay." + ext)
        original.write_bytes(source)
        fields = ["IFD0:Artist=Liu"]
        if has_expat:
            fields += ["XMP-dc:Title=Blue"]
        if ext == "psd":
            fields += ["IPTC:Keywords=forest", "IPTC:Keywords=lake"]
        run("--input", original, "--output", output, *fields)
        data = output.read_bytes()
        assert original.read_bytes() == source and data != source
        result = run("--input", output, "--output", replay, *fields)
        assert b"created=0 " in result and replay.read_bytes() == data
        if ext == "jp2":
            kept, added = [], {}
            for kind, payload, box in jp2_boxes(data):
                if kind == b"uuid" and payload[:16] in (EXIF_UUID, XMP_UUID):
                    assert payload[:16] not in added
                    added[payload[:16]] = payload[16:]
                else:
                    kept.append(box)
            assert b"".join(kept) == source
            exif, xmp = added[EXIF_UUID], added.get(XMP_UUID)
        else:
            old, resources, pad, image = psd_sections(source)
            new, updated, pad2, image2 = psd_sections(data)
            assert (new, pad2, image2) == (old, pad, image)
            assert [item for item in updated if item[0] not in (0x422, 0x424, 0x404)] == resources
            selected = {key: value for key, value, _ in updated}
            assert len(selected) == len(updated)
            assert b"forest" in selected[0x404] and b"lake" in selected[0x404]
            exif, xmp = selected[0x422], selected.get(0x424)
        assert exif.startswith((b"II*\0", b"MM\0*")) and b"Liu\0" in exif
        if has_expat:
            root = ET.fromstring(xmp)
            assert root.find(".//{http://purl.org/dc/elements/1.1/}title")[0][0].text == "Blue"
        else:
            assert xmp is None
        if has_expat:
            check_frame_facts(run, work, ext)
    if has_expat:
        check_psd_camera_raw_marker(run, work)
        check_psd_legacy_signed_color_space(run, work)
    for i, (source, field) in enumerate((
        (jp2_image(), "IPTC:Keywords=unsupported"),
        (jp2_image().replace(b"jp2 ", b"jph "), "IFD0:Artist=Other"),
        (jp2_image().replace(b"jp2 ", b"jpx "), "IFD0:Artist=Other"),
        (jp2_image().replace(b"jp2c\xff\x4f", b"jp2c\0\0"), "IFD0:Artist=Other"),
        (psd_image(), "IFD0:Orientation=6"),
        (psd_image().replace(b"8BPS\0\1", b"8BPS\0\2"), "IFD0:Artist=Other"),
        (psd_image()[:33], "IFD0:Artist=Other"),
    )):
        original = work / f"unsupported-{i}.bin"
        original.write_bytes(source)
        out = work / f"rejected-{i}.bin"
        run("--input", original, "--output", out, "IFD0:Copyright=Team", field, success=False)
        assert not out.exists() and original.read_bytes() == source


def check_frame_facts(run, work, ext):
    # The old packet describes the same image after a named addition.
    media_type = "image/jp2" if ext == "jp2" else "image/vnd.adobe.photoshop"
    packet = (
        '<x:xmpmeta xmlns:x="adobe:ns:meta/">'
        '<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
        '<rdf:Description about="urn:document:original" xmlns:tiff="http://ns.adobe.com/tiff/1.0/" '
        'xmlns:dc="http://purl.org/dc/elements/1.1/" '
        'xmlns:photoshop="http://ns.adobe.com/photoshop/1.0/" '
        f'tiff:Orientation="1" photoshop:ColorMode="3" dc:format="{media_type}">'
        '<photoshop:DocumentAncestors><rdf:Bag><rdf:li>urn:parent</rdf:li>'
        '</rdf:Bag></photoshop:DocumentAncestors>'
        '<photoshop:TextLayers><rdf:Bag><rdf:li rdf:parseType="Resource">'
        '<photoshop:LayerName>Type</photoshop:LayerName>'
        '<photoshop:LayerText>Caption</photoshop:LayerText>'
        '</rdf:li></rdf:Bag></photoshop:TextLayers></rdf:Description>'
        '</rdf:RDF></x:xmpmeta>'
    ).encode()
    if ext == "jp2":
        source = jp2_image() + struct.pack(">I4s", 8 + len(packet), b"xml ") + packet
    else:
        record = b"8BIM\x04\x24\003abc" + struct.pack(">I", len(packet)) + packet
        source = psd_image(extra=record + bytes(len(packet) % 2))
    original = work / ("old-packet." + ext)
    original.write_bytes(source)
    for index, fields in enumerate([[], ["IFD0:Artist=Kai"]]):
        output = work / f"new-packet-{index}.{ext}"
        run("--input", original, "--output", output, "XMP-photoshop:Headline=Water", *fields)
        if ext == "jp2":
            xml, = (body[16:] for kind, body, _ in jp2_boxes(output.read_bytes())
                    if kind == b"uuid" and body[:16] == XMP_UUID)
        else:
            _, records, _, _ = psd_sections(output.read_bytes())
            xml, = (body for key, body, raw in records
                    if key == 0x424 and raw[6:10] == b"\003abc")
        root = ET.fromstring(xml)
        ns = {"rdf": "http://www.w3.org/1999/02/22-rdf-syntax-ns#",
              "ps": "http://ns.adobe.com/photoshop/1.0/"}
        description, = root.findall(".//rdf:RDF/rdf:Description", ns)
        assert description.get("{" + ns["rdf"] + "}about") == "urn:document:original"
        assert description.findtext("ps:DocumentAncestors/rdf:Bag/rdf:li", namespaces=ns) == "urn:parent"
        layer, = description.findall("ps:TextLayers/rdf:Bag/rdf:li", ns)
        assert layer.findtext("ps:LayerName", namespaces=ns) == "Type"
        assert layer.findtext("ps:LayerText", namespaces=ns) == "Caption"
        for uri, name, value in (
            ("http://ns.adobe.com/tiff/1.0/", "Orientation", "1"),
            ("http://ns.adobe.com/photoshop/1.0/", "ColorMode", "3"),
            ("http://ns.adobe.com/photoshop/1.0/", "Headline", "Water"),
            ("http://purl.org/dc/elements/1.1/", "format", media_type),
        ):
            assert root.find(".//{" + uri + "}" + name).text == value


def check_psd_camera_raw_marker(run, work):
    crs_ns = "http://ns.adobe.com/camera-raw-settings/1.0/"
    xmp_ns = "http://ns.adobe.com/xap/1.0/"
    photoshop_ns = "http://ns.adobe.com/photoshop/1.0/"
    rdf_ns = "http://www.w3.org/1999/02/22-rdf-syntax-ns#"

    def make_packet(marker, exposure=None):
        raw_setting = ""
        if exposure is not None:
            raw_setting = f"<crs:Exposure2012>{exposure}</crs:Exposure2012>"
        return (
            '<x:xmpmeta xmlns:x="adobe:ns:meta/">'
            '<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
            '<rdf:Description rdf:about="urn:document:original" '
            'xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/" '
            'xmlns:xmp="http://ns.adobe.com/xap/1.0/" '
            'xmlns:photoshop="http://ns.adobe.com/photoshop/1.0/">'
            f"<crs:AlreadyApplied>{marker}</crs:AlreadyApplied>"
            f"{raw_setting}"
            "<xmp:CreatorTool>Existing tool</xmp:CreatorTool>"
            "<photoshop:DocumentAncestors><rdf:Bag><rdf:li>urn:parent</rdf:li>"
            "</rdf:Bag></photoshop:DocumentAncestors>"
            "</rdf:Description></rdf:RDF></x:xmpmeta>"
        ).encode()

    def document(packet):
        record = b"8BIM\x04\x24\x03abc" + struct.pack(">I", len(packet)) + packet
        return psd_image(extra=record + bytes(len(packet) % 2))

    def output_xmp(path):
        _, resources, _, _ = psd_sections(path.read_bytes())
        packets = [payload for key, payload, raw in resources
                   if key == 0x424 and raw[6:10] == b"\x03abc"]
        assert len(packets) == 1
        return ET.fromstring(packets[0])

    for index, marker in enumerate(("True", "False")):
        original = work / f"psd-already-applied-{index}.psd"
        original.write_bytes(document(make_packet(marker)))
        for mode, fields in (
            ("xmp", ["XMP-photoshop:Headline=Water"]),
            ("mixed", ["IFD0:Artist=Kai", "XMP-photoshop:Headline=Water",
                       "IPTC:Keywords=lake"]),
        ):
            output = work / f"psd-already-applied-{index}-{mode}.psd"
            report = run("--input", original, "--output", output, *fields)
            assert b"created=" in report
            root = output_xmp(output)
            assert root.find(f".//{{{crs_ns}}}AlreadyApplied").text == marker
            assert root.find(f".//{{{photoshop_ns}}}Headline").text == "Water"
            assert root.find(f".//{{{xmp_ns}}}CreatorTool").text == "Existing tool"
            ancestors = root.findall(f".//{{{photoshop_ns}}}DocumentAncestors"
                                     f"/{{{rdf_ns}}}Bag/{{{rdf_ns}}}li")
            assert [entry.text for entry in ancestors] == ["urn:parent"]
            if mode == "mixed":
                _, resources, _, _ = psd_sections(output.read_bytes())
                selected = {key: payload for key, payload, _ in resources}
                assert b"Kai\0" in selected[0x422]
                assert b"lake" in selected[0x404]

            replay = work / f"psd-already-applied-{index}-{mode}-replay.psd"
            replay_report = run("--input", output, "--output", replay, *fields)
            assert b"created=0" in replay_report
            assert replay.read_bytes() == output.read_bytes()

    for index, packet in enumerate((
        make_packet("True", exposure="+0.35"),
        make_packet("maybe"),
        make_packet("<rdf:Seq><rdf:li>True</rdf:li></rdf:Seq>"),
    )):
        original = work / f"psd-unsupported-crs-{index}.psd"
        source = document(packet)
        original.write_bytes(source)
        rejected = work / f"psd-unsupported-crs-{index}-rejected.psd"
        run("--input", original, "--output", rejected,
            "XMP-photoshop:Headline=Water", success=False)
        assert not rejected.exists() and original.read_bytes() == source


def check_psd_legacy_signed_color_space(run, work):
    exif_ns = "http://ns.adobe.com/exif/1.0/"
    xmp_ns = "http://ns.adobe.com/xap/1.0/"
    photoshop_ns = "http://ns.adobe.com/photoshop/1.0/"

    def make_packet(color_space="-1", marker=None, exposure=None):
        crs_namespace = (
            'xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/" '
            if marker is not None or exposure is not None else ""
        )
        crs_setting = ""
        if marker is not None:
            crs_setting += f"<crs:AlreadyApplied>{marker}</crs:AlreadyApplied>"
        if exposure is not None:
            crs_setting += f"<crs:Exposure2012>{exposure}</crs:Exposure2012>"
        return (
            '<x:xmpmeta xmlns:x="adobe:ns:meta/">'
            '<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
            '<rdf:Description rdf:about="urn:document:original" '
            'xmlns:exif="http://ns.adobe.com/exif/1.0/" '
            'xmlns:xmp="http://ns.adobe.com/xap/1.0/" '
            f'{crs_namespace}'
            f'exif:ColorSpace="{color_space}" exif:PixelXDimension="2" '
            'xmp:CreatorTool="Existing tool">'
            f"{crs_setting}</rdf:Description>"
            '</rdf:RDF></x:xmpmeta>'
        ).encode()

    def xmp_record(packet):
        record = b"8BIM\x04\x24\x03abc" + struct.pack(">I", len(packet)) + packet
        return record + bytes(len(packet) % 2)

    zero_tail = bytes(12)
    rdf_about = "{http://www.w3.org/1999/02/22-rdf-syntax-ns#}about"

    for mode, packet, fields in (
        ("headline", make_packet(), ["XMP-photoshop:Headline=Water"]),
        ("mixed", make_packet(), ["IFD0:Artist=Kai",
                                  "XMP-photoshop:Headline=Water",
                                  "IPTC:Keywords=lake"]),
        ("already-applied", make_packet(marker="True"),
         ["XMP-photoshop:Headline=Water"]),
    ):
        source = psd_image(extra=xmp_record(packet) + zero_tail)
        rdf_close = packet.index(b"</rdf:RDF>")
        original = work / f"psd-legacy-color-{mode}.psd"
        original.write_bytes(source)
        output = work / f"psd-legacy-color-{mode}-updated.psd"
        report = run("--input", original, "--output", output, *fields)
        assert b"created=" in report
        assert original.read_bytes() == source
        _, resources, tail, _ = psd_sections(output.read_bytes())
        assert tail == zero_tail
        packets = [payload for key, payload, raw in resources
                   if key == 0x424 and raw[6:10] == b"\x03abc"]
        assert len(packets) == 1
        updated = packets[0]
        assert updated[:rdf_close] == packet[:rdf_close]
        assert updated.endswith(packet[rdf_close:])
        root = ET.fromstring(updated)
        descriptions = root.findall(
            ".//{http://www.w3.org/1999/02/22-rdf-syntax-ns#}Description")
        assert len(descriptions) == 2
        retained, created = descriptions
        assert retained.get(rdf_about) == "urn:document:original"
        assert retained.get("{" + exif_ns + "}ColorSpace") == "-1"
        assert retained.get("{" + exif_ns + "}PixelXDimension") == "2"
        assert retained.get("{" + xmp_ns + "}CreatorTool") == "Existing tool"
        if mode == "already-applied":
            crs_ns = "http://ns.adobe.com/camera-raw-settings/1.0/"
            assert retained.findtext("{" + crs_ns + "}AlreadyApplied") == "True"
        assert created.get(rdf_about) == "urn:document:original"
        headlines = created.findall(".//{" + photoshop_ns + "}Headline")
        assert [item.text for item in headlines] == ["Water"]
        if mode == "mixed":
            selected = {key: payload for key, payload, _ in resources}
            assert b"Kai\0" in selected[0x422]
            assert b"lake" in selected[0x404]

        replay = work / f"psd-legacy-color-{mode}-replay.psd"
        replay_report = run("--input", output, "--output", replay, *fields)
        assert b"created=0" in replay_report
        assert replay.read_bytes() == output.read_bytes()

    packet = make_packet()
    read_only = (
        b'<?xpacket begin="" id="W5M0MpCehiHzreSzNTczkc9d"?>'
        + packet + b'<?xpacket end="r"?>'
    )
    for name, records in (
        ("unsigned", xmp_record(make_packet(color_space="-2"))),
        ("exposure", xmp_record(make_packet(marker="True", exposure="+0.35"))),
        ("duplicate", xmp_record(packet) * 2),
        ("read-only", xmp_record(read_only)),
    ):
        original = work / f"psd-legacy-color-{name}.psd"
        source = psd_image(extra=records)
        original.write_bytes(source)
        rejected = work / f"psd-legacy-color-{name}-out.psd"
        run("--input", original, "--output", rejected,
            "XMP-photoshop:Headline=Water", success=False)
        assert not rejected.exists() and original.read_bytes() == source
