# SPDX-License-Identifier: Apache-2.0
"""Wire checks for structured, localized and request-local XMP creation."""

import re
import xml.etree.ElementTree as ET


CONTACT = (
    ("CreatorAddress", "CiAdrExtadr", "1 Market Street"),
    ("CreatorCity", "CiAdrCity", "Rome"),
    ("CreatorRegion", "CiAdrRegion", "Lazio"),
    ("CreatorPostalCode", "CiAdrPcode", "00100"),
    ("CreatorCountry", "CiAdrCtry", "Italy"),
    ("CreatorWorkTelephone", "CiTelWork", "+1 555 0100"),
    ("CreatorWorkEmail", "CiEmailWork", "info@example.org"),
    ("CreatorWorkURL", "CiUrlWork", "https://example.org/"),
)
LOCATION = (
    ("Sublocation", "Center"), ("City", "Florence"), ("ProvinceState", "Tuscany"),
    ("CountryName", "Italy"), ("CountryCode", "ITA"), ("WorldRegion", "Europe"),
    ("LocationName", "Florence"), ("LocationName-it", "Firenze"),
    ("LocationId", "urn:example:one"), ("LocationId", "urn:example:two"),
)
NS = {
    "core": "http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/",
    "ext": "http://iptc.org/std/Iptc4xmpExt/2008-02-29/",
    "plus": "http://ns.useplus.org/ldf/xmp/1.0/",
    "mwg": "http://www.metadataworkinggroup.com/schemas/regions/",
    "stDim": "http://ns.adobe.com/xap/1.0/sType/Dimensions#",
    "stArea": "http://ns.adobe.com/xmp/sType/Area#",
    "xmp": "http://ns.adobe.com/xap/1.0/",
    "rights": "http://ns.adobe.com/xap/1.0/rights/",
    "rdf": "http://www.w3.org/1999/02/22-rdf-syntax-ns#",
    "lab": "urn:example:lab",
    "staff": "urn:example:staff",
}
LANG = "{http://www.w3.org/XML/1998/namespace}lang"


def structured_fields(width, height=2, aliases=False):
    fields = [
        ("XMP-iptcCore:" + ("CreatorContactInfo/" + leaf if aliases else name), value)
        for name, leaf, value in CONTACT
    ]
    fields += [("XMP-xmpRights:Owner", value) for value in ("Agency", "Archive")]
    fields += [("XMP-iptcExt:LocationCreated[1]/" + key, value) for key, value in (
        ("Sublocation", "Bridge"), ("City", "Paris"), ("ProvinceState", "Ile-de-France"),
        ("CountryName", "France"), ("CountryCode", "FR"), ("WorldRegion", "Europe"),
        ("LocationName", "Paris"), ("LocationId", "urn:example:paris"),
    )]
    fields += [("XMP-iptcExt:LocationShown[2]/City", "Venice")]
    fields += [("XMP-iptcExt:LocationShown[1]/" + key, value) for key, value in LOCATION]
    fields += [
        ("XMP-plus:Licensee[2]/LicenseeName", "Archive"),
        ("XMP-plus:Licensee[1]/LicenseeID", "urn:example:press"),
        ("XMP-plus:Licensee[1]/LicenseeName", "Press"),
    ]
    root = "XMP-iptcExt:ImageRegion[1]/"
    fields += [(root + key, value) for key, value in (
        ("rId", "box"), ("Name-fr", "Visage"), ("Name", "Face"),
        ("rRole[1]/Name", "Subject"), ("rRole[1]/xmp:Identifier", "urn:role:1"),
        ("rRole[1]/xmp:Identifier", "urn:role:2"),
        ("rCtype[1]/Name", "Person"), ("rCtype[1]/xmp:Identifier", "urn:type:1"),
    )]
    for index, shape, unit, coordinates in (
        (1, "rectangle", "relative", [("X", "0.2"), ("Y", "0.1"), ("W", "0.3"), ("H", "0.4")]),
        (2, "circle", "pixel", [("X", "1"), ("Y", "1"), ("Rx", "0.5")]),
        (3, "polygon", "relative", [
            ("Vertices[2]/rbX", "0.5"), ("Vertices[1]/rbY", "0.2"),
            ("Vertices[1]/rbX", "0.1"), ("Vertices[2]/rbY", "0.6"),
        ]),
    ):
        prefix = f"XMP-iptcExt:ImageRegion[{index}]/RegionBoundary/rb"
        fields += [(prefix + key, value) for key, value in [
            ("Shape", shape), ("Unit", unit), *coordinates,
        ]]
    mwg = "XMP-mwg-rs:Regions/"
    fields += [(mwg + "AppliedToDimensions/stDim:" + key, value) for key, value in (
        ("w", str(width)), ("h", str(height)), ("unit", "pixel"),
    )]
    fields += [(mwg + "RegionList[1]/" + key, value) for key, value in (
        ("Name", "Sam"), ("Type", "Face"), ("Description", "Foreground"),
        ("Area/stArea:x", "0.5"), ("Area/stArea:y", "0.4"),
        ("Area/stArea:w", "0.1"), ("Area/stArea:h", "0.2"),
        ("Area/stArea:unit", "normalized"),
    )]
    return fields


def _children(node, path):
    values = node.findall(path, NS)
    assert values, path
    return values


def _single(node, path):
    value, = _children(node, path)
    return value


def _items(node, path):
    return _children(node, path + "/rdf:li")


def _texts(node, path):
    return [value.text for value in _items(node, path)]


def _languages(node, path):
    return [(value.get(LANG), value.text) for value in _items(node, path + "/rdf:Alt")]


def _fields(node, prefix, names):
    return [_single(node, prefix + ":" + name).text for name in names]


def check_structured_packet(data, width, height=2):
    packet = ET.fromstring(data)
    contact = _single(packet, ".//core:CreatorContactInfo")
    assert _fields(contact, "core", [leaf for _, leaf, _ in CONTACT]) == [
        value for _, _, value in CONTACT
    ]
    assert _texts(packet, ".//rights:Owner/rdf:Bag") == ["Agency", "Archive"]
    where, = _items(packet, ".//ext:LocationCreated/rdf:Bag")
    assert _fields(where, "ext", [name for name, _ in LOCATION[:6]]) == [
        "Bridge", "Paris", "Ile-de-France", "France", "FR", "Europe",
    ]
    assert _languages(where, "ext:LocationName") == [("x-default", "Paris")]
    assert _texts(where, "ext:LocationId/rdf:Bag") == ["urn:example:paris"]
    one, two = _items(packet, ".//ext:LocationShown/rdf:Bag")
    for name, value in LOCATION[:6]:
        assert _single(one, "ext:" + name).text == value
    assert _languages(one, "ext:LocationName") == [("x-default", "Florence"), ("it", "Firenze")]
    assert _texts(one, "ext:LocationId/rdf:Bag") == ["urn:example:one", "urn:example:two"]
    assert _single(two, "ext:City").text == "Venice"
    press, archive = _items(packet, ".//plus:Licensee/rdf:Seq")
    assert _fields(press, "plus", ("LicenseeName", "LicenseeID")) == ["Press", "urn:example:press"]
    assert _single(archive, "plus:LicenseeName").text == "Archive"
    box, circle, polygon = _items(packet, ".//ext:ImageRegion/rdf:Bag")
    assert _single(box, "ext:rId").text == "box"
    assert _languages(box, "ext:Name") == [("x-default", "Face"), ("fr", "Visage")]
    for key, label, identifiers in (
        ("rRole", "Subject", ["urn:role:1", "urn:role:2"]),
        ("rCtype", "Person", ["urn:type:1"]),
    ):
        term, = _items(box, "ext:" + key + "/rdf:Bag")
        assert _languages(term, "ext:Name") == [("x-default", label)]
        assert _texts(term, "xmp:Identifier/rdf:Bag") == identifiers
    a, b, c = [_single(item, "ext:RegionBoundary") for item in (box, circle, polygon)]
    assert _fields(a, "ext", ("rbShape", "rbUnit", "rbX", "rbY", "rbW", "rbH")) == [
        "rectangle", "relative", "0.2", "0.1", "0.3", "0.4",
    ]
    assert _fields(b, "ext", ("rbShape", "rbUnit", "rbX", "rbY", "rbRx")) == [
        "circle", "pixel", "1", "1", "0.5",
    ]
    assert _fields(c, "ext", ("rbShape", "rbUnit")) == ["polygon", "relative"]
    assert [_fields(vertex, "ext", ("rbX", "rbY"))
            for vertex in _items(c, "ext:rbVertices/rdf:Seq")] == [["0.1", "0.2"], ["0.5", "0.6"]]
    regions = _single(packet, ".//mwg:Regions")
    assert _fields(_single(regions, "mwg:AppliedToDimensions"), "stDim", ("w", "h", "unit")) == [
        str(width), str(height), "pixel",
    ]
    face, = _items(regions, "mwg:RegionList/rdf:Bag")
    assert _fields(face, "mwg", ("Name", "Type", "Description")) == ["Sam", "Face", "Foreground"]
    assert _fields(_single(face, "mwg:Area"), "stArea", ("x", "y", "w", "h", "unit")) == [
        "0.5", "0.4", "0.1", "0.2", "normalized",
    ]


def check_structured_catalog(run, work):
    names = set()
    for alternate in (False, True):
        pairs = structured_fields(3, aliases=alternate)
        names.update(re.sub(r"\[\d+\]", "[]", name).removesuffix("-it").removesuffix("-fr")
                     for name, _ in pairs)
        output = "structured_alias.xmp" if alternate else "structured.xmp"
        run("--format", "xmp", "--output", output, *(key + "=" + value for key, value in pairs))
        check_structured_packet((work / output).read_bytes(), 3)
    return names


def custom_arguments():
    args = ["--xmp-namespace", "lab=urn:example:lab", "--xmp-namespace", "staff=urn:example:staff"]
    for field in ("XMLPacket=text", "Session=struct", "Session/Crew=seq", "Session/Crew[]/staff:Name=text",
                  "Session/Crew[]/?rdf:type=text", "Session/Labels=bag", "Session/Title=lang_alt"):
        args += ["--xmp-field", "XMP-lab:" + field]
    args += ["XMP-lab:XMLPacket=Project text"]
    return args + ["XMP-lab:Session/" + field for field in (
        "Crew[2]/staff:Name=Kim", "Crew[1]/staff:Name=Lee & Co", "Crew[1]/?rdf:type=Lead",
        "Labels=Night", "Labels=Night", "Title-it=Notte", "Title=Night",
    )]


def check_custom_arguments(run, work):
    args = custom_arguments()
    run("--format", "xmp", "--output", "custom.xmp", *args)
    data = (work / "custom.xmp").read_bytes()
    assert b'xmlns:lab="urn:example:lab"' in data and b'xmlns:staff="urn:example:staff"' in data
    packet = ET.fromstring(data)
    assert _single(packet, ".//lab:XMLPacket").text == "Project text"
    session = _single(packet, ".//lab:Session")
    first, second = _items(session, "lab:Crew/rdf:Seq")
    assert _single(first, "rdf:value/staff:Name").text == "Lee & Co"
    assert _single(first, "rdf:type").text == "Lead"
    assert _single(second, "staff:Name").text == "Kim"
    assert _texts(session, "lab:Labels/rdf:Bag") == ["Night", "Night"]
    assert _languages(session, "lab:Title") == [("x-default", "Night"), ("it", "Notte")]
    for invalid in (["--xmp-namespace", "dc=urn:reserved"], ["--xmp-field", "XMP-lab:Extra=wrong"],
                    ["XMP-lab:Missing=one"], ["XMP-lab:Session/Crew[4]/staff:Name=Gap"]):
        run("--format", "xmp", "--output", "bad.xmp", *args, *invalid, success=False)
        assert not (work / "bad.xmp").exists()
