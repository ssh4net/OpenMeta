# SPDX-License-Identifier: Apache-2.0
"""Independent values and RDF shapes for the IPTC Extension authoring catalog."""

import re
import xml.etree.ElementTree as ET

from cli_metacreate_structures import LANG, NS

VOCAB = "http://ns.useplus.org/ldf/vocab/"
SOURCE = "http://cv.iptc.org/newscodes/digitalsourcetype/digitalCapture"
LANGUAGE = "http://www.w3.org/ns/odrl/2/"
TERM = {
    "CvTermName": {"x-default": "Painting", "de": "Gemälde"},
    "CvTermId": "https://example.org/art/painting",
    "CvId": "https://example.org/art",
    "CvTermRefinedAbout": "https://example.org/refined",
}
ARTWORK = {
    "AOCircaDateCreated": "Late nineteenth century",
    "AOCopyrightNotice": "Archive",
    "AOCurrentCopyrightOwnerName": "Studio",
    "AOCurrentLicensorName": "Gallery",
    "AOSource": "Collection",
    "AOSourceInvNo": "0021",
    "AOTitle": {"x-default": "Light", "de": "Licht"},
    "AOContentDescription": {"x-default": "Bridge"},
    "AOContributionDescription": {"x-default": "Ink"},
    "AOPhysicalDescription": {"x-default": "Paper"},
    "AOCreator": ("First", "Second"),
    "AOCreatorId": ("urn:creator:1", "urn:creator:2"),
    "AOCurrentCopyrightOwnerId": "urn:owner:2",
    "AOCurrentLicensorId": "urn:agent:2",
    "AOSourceInvURL": "https://example.org/art/0021",
    "AODateCreated": "2025-04-07",
    "AOStylePeriod": ["Spring", "Summer"],
}
PERSON = {
    "PersonName": {"x-default": "Kim", "de": "K."},
    "PersonDescription": {"x-default": "Curator"},
    "PersonId": ["urn:curator:1", "urn:author:1"],
    "PersonCharacteristic": [TERM],
}
EXT = {
    "AdditionalModelInformation": "Model info",
    "AIPromptInformation": "Example prompt",
    "AIPromptWriterName": "Pat",
    "AISystemUsed": "Example system",
    "AISystemVersionUsed": "2.1",
    "DigitalImageGUID": "urn:uuid:b4b370a2-c2bc-4b29-a034-458a28ed8bbb",
    "DigitalSourceType": SOURCE,
    "Event": {"x-default": "Opening", "de": "Eröffnung"},
    "EventID": ["urn:show:1", "urn:show:2"],
    "MaxAvailHeight": "3000",
    "MaxAvailWidth": "4000",
    "ModelAge": ["0", "37"],
    "OrganisationInImageCode": ["A12", "B83"],
    "OrganisationInImageName": ["North", "South"],
}
PLUS = {
    "DataMining": VOCAB + "DMI-PROHIBITED",
    "ImageSupplierImageID": "ID-21",
    "MinorModelAgeDisclosure": VOCAB + "AG-A18",
    "ModelReleaseID": ["mr-A", "mr-B"],
    "ModelReleaseStatus": VOCAB + "MR-UMR",
    "OtherConstraints": {"x-default": "Local use", "de": "Lokal"},
    "PropertyReleaseID": ["pr-A", "pr-B"],
    "PropertyReleaseStatus": VOCAB + "PR-UPR",
}
EXT_RECORDS = {
    "ArtworkOrObject": [ARTWORK, {"AOTitle": {"x-default": "Evening"}}],
    "PersonInImageWDetails": [PERSON],
    "ProductInImage": [{
        "ProductName": {"x-default": "Brush"},
        "ProductDescription": {"x-default": "Soft"},
        "ProductId": ["urn:sku:1", "urn:sku:2"],
        "ProductGTIN": "00012345600012",
    }],
    "AboutCvTerm": [TERM],
    "Genre": [TERM],
    "Contributor": [{
        "Name": {"x-default": "Contributor"},
        "Role": ["drawing", "ink"],
        "xmp:Identifier": ["urn:who:4", "urn:who:5"],
    }],
    "RegistryId": [{"RegItemId": "art-21", "RegOrgId": "urn:registry:acme",
                    "RegEntryRole": "urn:role:collection"}],
    "EmbdEncRightsExpr": [{
        "EncRightsExpr": '{"permission":"test"}', "RightsExprEncType": "application/json",
        "RightsExprLangId": LANGUAGE,
    }],
    "LinkedEncRightsExpr": [{
        "LinkedRightsExpr": "https://example.org/license",
        "RightsExprEncType": "application/json", "RightsExprLangId": LANGUAGE,
    }],
}
PLUS_RECORDS = {
    "ImageCreator": ({"ImageCreatorName": "Sun", "ImageCreatorID": "creator-5"},
                     {"ImageCreatorName": "Moon"}),
    "ImageSupplier": ({"ImageSupplierName": "Agency", "ImageSupplierID": "agency-7"},),
    "CopyrightOwner": ({"CopyrightOwnerName": "Jones", "CopyrightOwnerID": "owner-3"},),
    "Licensor": ({"LicensorName": "Blue", "LicensorID": "lic-4",
                  "LicensorEmail": "lee@example.org", "LicensorURL": "https://example.org/"},),
}
WIRE = {
    "AdditionalModelInformation": "AddlModelInfo",
    "DigitalImageGUID": "DigImageGUID",
    "EventID": "EventId",
}


def _groups(records):
    yield "iptcExt", "ext", EXT
    yield "plus", "plus", PLUS
    if records:
        yield "iptcExt", "ext", EXT_RECORDS
        yield "plus", "plus", PLUS_RECORDS


def _assign(prefix, fields):
    for key, value in fields.items():
        name = prefix + key
        if isinstance(value, dict):
            for lang, text in value.items():
                yield (name if lang == "x-default" else name + "-" + lang), text
        elif isinstance(value, (tuple, list)):
            for i, item in enumerate(value, 1):
                if isinstance(item, dict):
                    yield from _assign(f"{name}[{i}]/", item)
                else:
                    yield name, item
        else:
            yield name, value


def extension_fields(records=True):
    return [item for group, _, fields in _groups(records)
            for item in _assign("XMP-" + group + ":", fields)]


def _assert_fields(root, prefix, fields, deep=False):
    for key, wanted in fields.items():
        tag = key if ":" in key else prefix + ":" + WIRE.get(key, key)
        nodes = root.findall((".//" if deep else "") + tag, NS)
        assert len(nodes) == 1, (tag, len(nodes))
        node, = nodes
        if isinstance(wanted, str):
            assert not len(node) and node.text == wanted, (tag, node.text, wanted)
            continue
        kind = "Alt" if isinstance(wanted, dict) else "Seq" if isinstance(wanted, tuple) else "Bag"
        assert len(node) == 1 and node[0].tag == "{" + NS["rdf"] + "}" + kind, (tag, kind)
        items = node[0].findall("rdf:li", NS)
        assert len(items) == len(wanted), tag
        if isinstance(wanted, dict):
            assert {x.get(LANG): x.text for x in items} == wanted, tag
            continue
        for child, expected in zip(items, wanted):
            if isinstance(expected, dict):
                _assert_fields(child, prefix, expected)
            else:
                assert child.text == expected, (tag, child.text, expected)


def check_extension_packet(data, records=True):
    root = ET.fromstring(data)
    for _, prefix, fields in _groups(records):
        _assert_fields(root, prefix, fields, True)


def check_extension_catalog(run, work):
    fields = extension_fields()
    run("--format", "xmp", "--output", "extension.xmp",
        *(name + "=" + value for name, value in fields))
    check_extension_packet((work / "extension.xmp").read_bytes())
    # With no scalar sibling, the record still needs its own container.
    few = {"ArtworkOrObject": [{"AOCreator": ("A.", "B.")}],
           "PersonInImageWDetails": [{"PersonName": {"x-default": "K."}}],
           "ProductInImage": [{"ProductDescription": {"de": "Buch"}}]}
    run("--format", "xmp", "--output", "sparse.xmp",
        *(k + "=" + v for k, v in _assign("XMP-iptcExt:", few)))
    _assert_fields(ET.parse(work / "sparse.xmp").getroot(), "ext", few, True)
    aliases = ["XMP-iptcExt:AddlModelInfo", "XMP-iptcExt:DigImageGUID"]
    run("--format", "xmp", "--output", "extension-alias.xmp",
        aliases[0] + "=Extra", aliases[1] + "=urn:item:22")
    _assert_fields(ET.parse(work / "extension-alias.xmp").getroot(), "ext",
                   {"AddlModelInfo": "Extra", "DigImageGUID": "urn:item:22"}, True)
    return set(aliases) | {re.sub(r"\[\d+\]", "[]", name).removesuffix("-de")
                           for name, _ in fields}
