# SPDX-License-Identifier: Apache-2.0
"""Two distinct sets of wire values for the IIM, location and rights groups."""

import re
import struct
import xml.etree.ElementTree as ET


VOCAB = "http://ns.useplus.org/ldf/vocab/"
NS = {
    "ext": "http://iptc.org/std/Iptc4xmpExt/2008-02-29/",
    "plus": "http://ns.useplus.org/ldf/xmp/1.0/",
    "exif": "http://ns.adobe.com/exif/1.0/",
    "xmp": "http://ns.adobe.com/xap/1.0/",
    "rdf": "http://www.w3.org/1999/02/22-rdf-syntax-ns#",
}


def iim_values(second=False):
    """Dataset, spelling, input and exact record-2 payload."""
    i = int(second)
    return [
        (55, "DateCreated", ("2025:12:08", "2025-09-13")[i], ("20251208", "20250913")[i]),
        (60, "TimeCreated", ("11:14:52+09:00", "20:42:04+08:00")[i],
         ("111452+0900", "204204+0800")[i]),
        (62, "DigitalCreationDate", ("20251209", "20250916")[i], ("20251209", "20250916")[i]),
        (63, "DigitalCreationTime", ("14:42:07+07:00", "21:36:03+08:00")[i],
         ("144207+0700", "213603+0800")[i]),
        (65, "OriginatingProgram", "Studio " + str(i), "Studio " + str(i)),
        (70, "ProgramVersion", "1." + str(i), "1." + str(i)),
        (118, "Contact", "Desk " + str(i), "Desk " + str(i)),
        (118, "Contact", "Office " + str(i), "Office " + str(i)),
    ]


def xmp_values(second=False):
    i = int(second)
    fields = {"XMP-plus:CopyrightStatus": VOCAB + ("CS-PRO", "CS-PUB")[i]}
    for n, record in enumerate(("LocationCreated", "LocationShown"), start=2*i):
        key = "XMP-iptcExt:" + record + "[1]/"
        fields[key + "exif:GPSLatitude"] = str(12+n) + ",15,0N"
        fields[key + "exif:GPSLongitude"] = str(34+n) + ",30,0W"
        fields[key + "exif:GPSAltitude"] = str(213+2*n) + "/2"
        fields[key + "exif:GPSAltitudeRef"] = str((n+i) % 2)
        fields[key + "xmp:Identifier"] = ["urn:location:" + str(n), "urn:site:" + str(n)]
    records = {
        "StreetAddress": "Main Street " + str(i),
        "ExtendedAddress": "Unit " + str(i),
        "City": "City " + str(i),
        "Region": "Region " + str(i),
        "PostalCode": "0123" + str(i),
        "Country": ("France", "Italy")[i],
        "Telephone1": "+1202555011" + str(i),
        "TelephoneType1": VOCAB + ("work", "home")[i],
        "Telephone2": "+1202555012" + str(i),
        "TelephoneType2": VOCAB + ("cell", "fax")[i],
    }
    for key, value in records.items():
        fields["XMP-plus:Licensor[1]/Licensor" + key] = value
    return fields


def photographic_fields(second=False, native=True):
    fields = []
    if native:
        fields.extend(("IPTC:" + name, value) for _, name, value, _ in iim_values(second))
    for key, value in xmp_values(second).items():
        fields.extend((key, item) for item in (value if isinstance(value, list) else [value]))
    return fields


def check_iim(data, second=False):
    actual = []
    offset = 0
    while offset < len(data):
        prefix, record, dataset, size = struct.unpack_from(">BBBH", data, offset)
        assert (prefix, record) == (28, 2)
        offset += 5
        actual.append((dataset, data[offset:offset + size].decode("ascii")))
        offset += size
    assert offset == len(data)
    assert actual == [(dataset, wire) for dataset, _, _, wire in iim_values(second)]


def check_packet(data, second=False):
    packet = ET.fromstring(data)
    for key, value in xmp_values(second).items():
        if "/" not in key:
            path = ".//plus:CopyrightStatus"
        else:
            root, member = key.split("/")
            if root == "XMP-plus:Licensor[1]":
                path = ".//plus:Licensor/rdf:Seq/rdf:li/plus:" + member
            else:
                kind = root.split(":")[1].split("[")[0]
                path = ".//ext:" + kind + "/rdf:Bag/rdf:li/" + member
        node, = packet.findall(path, NS)
        if isinstance(value, list):
            assert len(node) == 1 and node[0].tag == "{" + NS["rdf"] + "}Bag"
            assert [item.text for item in node[0].findall("rdf:li", NS)] == value
        else:
            assert not len(node) and node.text == value, (key, value, node.text)


def check_photographic_catalog(run, work):
    fields = photographic_fields()
    for fmt, prefix, check in (("iptc", "IPTC:", check_iim), ("xmp", "XMP-", check_packet)):
        name = "photographic." + fmt
        run("--format", fmt, "--output", name,
            *(k + "=" + v for k, v in fields if k.startswith(prefix)))
        check((work / name).read_bytes())
    return {re.sub(r"\[\d+\]", "[]", name) for name, _ in fields}
