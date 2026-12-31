# Generic Typed Metadata Authoring

## Native EXR metadata

Authoring and typed editing contract 4 support per-part EXR keys through
`make_exr_attribute_key_view`. Use `metadata_typed_exr_key` in Python and
`metadata_typed_float` for F32 and F64. See [the transfer guide](sphinx/transfer_projection.rst)
for allowed values, reserved names, and C++ and Python examples.

## Custom structured XMP (0.8.26)

Explicit bounded custom Struct/Bag/Seq/LangAlt declarations share whole-tree
validation, transactional creation/editing and portable transfer. Authoring and
typed editing contracts are 3, structured editing is 2, validation is 2 and the
new declaration contract is 1. Opt-in decode retains kinds and exact custom
text; default flattening remains. ABI 4 is unfrozen and option layouts grow:
rebuild with matching headers/binaries. Snapshot wire 1 and prepared patch
contract 2 remain. See [structured XMP editing](structured_xmp_editing.md).

## ICC authoring and serialization (0.8.25)

ICC authoring/editing contracts 2 and canonical ICC serialization contract 1
support fresh host-provided header/tag data, transactional exact-key changes,
checked measure/write, deterministic layout and existing ICC carrier paths.
Profile IDs clear by default; dirty deletion intent is retained before transfer
filtering. Clean transfer compatibility remains, with corrected fixed-point
illuminant encoding. ABI 4 and existing layouts are retained. Full RDF authoring
remains open; ICC class/tag/color semantics stay host-owned.
See [ICC lifecycle contract](icc_authoring.md) for shapes, limits and compatibility.

## Structured XMP transactions (0.8.14)

Bounded whole-record, array-item and language-alternative creation/editing now
reuse canonical portable-XMP paths and one transactional typed edit. ABI 4 and
existing public layouts remain unchanged. See [structured XMP editing](structured_xmp_editing.md)
for supported scopes, preservation, limits and serialization behavior.

## Shared target-profile validation (0.8.13)

Opt-in primary-image EXIF checks now share explicit host target facts across
creation, typed editing and canonical serialization. Default detached behavior
is preserved. Option layouts grow under unfrozen ABI 4; rebuild consumers with
matching headers and binaries. See [the target-profile contract](target_profile_validation.md)
for profiles, required and forbidden fields, transaction behavior and limits.

`openmeta/metadata_authoring.h` provides the C++ contract-4 construction path for
applications that already know the exact metadata keys and types they need to
write. It complements the logical-field API in `metadata_creation.h`; it does
not replace that simpler API.

The API currently authors these writable families:

- EXIF/TIFF and DNG-style tags by IFD token plus numeric tag ID
- XMP properties by namespace URI plus property path
- IPTC-IIM datasets by record plus dataset number
- ICC header fields by byte offset and opaque typed tags by signature
- EXR metadata attributes by part index and exact name
- Native JPEG comments and PNG text fields by keyword and field

Unknown/private EXIF tags and custom XMP namespace URIs do not require an
OpenMeta registry update. Inputs are borrowed for the call and copied into a
new finalized `MetaStore`.

Use `make_comment_key_view()` or `make_png_text_key_view(keyword, field)`
for a detached native text entry. Python exposes `metadata_typed_comment_key()`
and `metadata_typed_png_text_key(keyword, field="text")`. PNG accepts
`text`, `language` and `translated_keyword`. The keyword is 1 to 79
printable Latin-1 bytes with single internal spaces. Python converts a
Unicode keyword to Latin-1. Values use ASCII or UTF-8. These typed
constructors validate individual entries. Use [named creation](creation.md)
to group languages, emit native text frames or add missing text to images.

## Transactional Construction

```cpp
#include "openmeta/metadata_authoring.h"

#include <array>

const std::array entries = {
    openmeta::MetadataAuthoringEntry {
        openmeta::make_exif_tag_key_view("ifd0", 0x010F),
        openmeta::make_value_view_text(
            "Example Camera", openmeta::TextEncoding::Ascii),
        openmeta::WireType { openmeta::WireFamily::Tiff, 2 },
        15,
    },
    openmeta::MetadataAuthoringEntry {
        openmeta::make_exif_tag_key_view("exififd", 0x829A),
        openmeta::make_value_view_urational(1, 125),
        openmeta::WireType { openmeta::WireFamily::Tiff, 5 },
        1,
    },
    openmeta::MetadataAuthoringEntry {
        openmeta::make_xmp_property_key_view(
            "urn:example:capture:1.0/", "Gain[1]"),
        openmeta::make_value_view_text(
            "1.25", openmeta::TextEncoding::Utf8),
    },
};

openmeta::MetadataAuthoringOptions options;
options.validation.context.has_dimensions = true;
options.validation.context.width = 4096;
options.validation.context.height = 2160;

openmeta::MetaStore store;
const openmeta::MetadataAuthoringResult result =
    openmeta::create_metadata_store(entries, &store, options);
```

`store` is replaced only after preflight, deep copy, finalization, and enabled
validation all succeed. On failure, `failed_entry` and `validation_issue`
identify the first actionable problem and the previous output remains intact.
Duplicate keys are preserved by default because metadata can legitimately be
multi-valued. Set `RejectExactKeys` when the host requires unique explicit
keys; known EXIF singleton duplicates are rejected by schema validation.

`MetaStore::reserve(blocks, entries, arena_bytes)` is also public for trusted
low-level construction. It changes capacity only and must be called before
finalization; active `constrain_resources()` ceilings are honored. The
transactional builder calculates and reserves its own capacity.

## Validation

`validate_entry()` and `validate_store()` in `openmeta/validate.h` are detached
from file decoding. Their first schema covers common TIFF, EXIF, GPS, and DNG
tags and checks:

- key and value shapes, scalar ranges, rational denominators, and text
- known tag IFD, TIFF type, count, and duplicate-singleton rules
- XMP namespace URI and supported property-path syntax
- entry, arena, value, key, and issue limits
- optional image dimensions, samples per pixel, CFA relationships, color-plane
  matrix counts, and related-entry consistency

Unknown/private EXIF tags remain allowed by default. Applications can change
`unknown_exif_tags` to warning or error. Validation is intentionally
extensible: absence from the initial schema does not mean that a private tag is
invalid.

The [standard EXIF inventory](exif_authoring_inventory.md) records the 0.5.9
baseline. In 0.5.10, all 64 previously missing reverse-target schemas are
registered, along with five Interop fields and three structural pointers.
Valid InteroperabilityIndex no longer fails because GPS uses the same numeric ID.
Successful detached-store validation does not establish complete-file EXIF
conformance.

Known capture/GPS fields now check their native types, counts and singleton
rules. Shared enum checks cover capture settings, Flash and LightSource.
Value checks also cover sensitivity scalars, rational denominators/sentinels,
lens and subject arrays, GPS references/bearings, ASCII text and encoded GPS
text prefixes. GainControl remains SHORT according to its detailed tag
definition. Malformed known values formerly accepted as unknown can now fail
default authoring, typed editing and canonical serialization.

Detached native data does not inherit XMP translator length/precision limits or
mandatory companion groups. Subsecond strings may exceed nine digits and retain
space padding. Native signed APEX denominators remain nonzero, including negative
values; the narrower reverse and portable contracts are unchanged. Native
focal-plane units 1 through 5 remain supported, while reverse translation accepts
only 2 and 3. Lens `0/0` is allowed only in its two unknown aperture slots.
GPS JIS, Unicode and undefined-code bodies remain opaque after prefix validation;
this check does not certify their character encoding. ASCII bodies must be 7-bit.
Pointer rules check type/count, not the existence or correctness of target IFDs.

Portable output applies the shared field checks before claiming a replacement.
When retained XMP is enabled, invalid managed native values leave eligible
existing properties available under the documented conflict policy.

Wire hints are optional. TIFF type hints are useful when one in-memory byte
payload may legally serialize as `BYTE`, `SBYTE`, or `UNDEFINED`. Array payloads
contain native in-memory elements; canonical TIFF serialization converts them
to its defined little-endian output.

## Custom XMP Scope

The builder accepts safe scalar and indexed custom properties now. Emit them
with `dump_xmp_portable()` using `include_existing_xmp = true` and
`XmpExistingNamespacePolicy::PreserveCustom`. The namespace URI identifies the property.
Portable output uses deterministic prefixes such as `omns1` by default.
Set `XmpPortableOptions::preferred_prefixes` to choose a custom prefix
for one write. See [the transfer editing guide](sphinx/transfer_editing.rst).
The builder still limits the supported RDF structures and qualifiers.

## Image Authority

Structural validity does not prove that metadata describes the encoded image.
The host remains authoritative for dimensions, channel layout, bit depth, CFA
layout, black/white levels, color transforms, exposure, and other image- or
frame-dependent facts. Supply validation context where available, and do not
reuse constant capture metadata for values that can vary per frame.

### Python typed entries

`create_metadata_store` accepts a list or tuple of `metadata_typed_entry`
objects. Build keys with `metadata_typed_exif_key(ifd, tag)` or
`metadata_typed_xmp_key(schema_ns, property_path)`. The Python factories
own the input until C++ completes its validation and copy.

```python
import openmeta as om

orientation = om.metadata_typed_exif_key("ifd0", 0x0112)
entry = om.metadata_typed_entry(orientation, om.metadata_typed_integer(om.MetaElementType.U16, 1))
doc = om.create_metadata_store([entry])
assert doc.find_exif("ifd0", 0x0112)[0].value() == 1
```

The other factories are `metadata_typed_text` for UTF-8 or ASCII,
`metadata_typed_urational`, `metadata_typed_srational` and
`metadata_typed_array`. Integer arrays take a list or tuple of integers.
Rational arrays take numerator and denominator pairs. For example,
`metadata_typed_array(MetaElementType.URational, [(1, 2), (3, 4)])` stores
two exact fractions. Select `MetadataAuthoringDuplicatePolicy.RejectExactKeys`
when duplicate keys must fail at creation. For writeback of custom XMP,
select `XmpExistingNamespacePolicy.PreserveCustom` on the relevant output
path. Creation alone does not select an export policy.

From 0.8.57, use `metadata_typed_iptc_key(record, dataset)` for IPTC-IIM,
`metadata_typed_icc_header_key(offset)` for ICC header fields and
`metadata_typed_icc_tag_key(signature)` for ICC tags. The signature is an
unsigned 32-bit integer. `metadata_typed_bytes` copies Python `bytes`,
including embedded zeros. Use `metadata_typed_xmp_container` to declare
an explicit custom XMP structure or list.

```python
import openmeta as om

uri = "urn:example:lab"
doc = om.create_metadata_store([
    om.metadata_typed_entry(om.metadata_typed_iptc_key(2, 5), om.metadata_typed_text("Sky")),
    om.metadata_typed_xmp_container(uri, "Tags", om.XmpContainerKind.Bag),
    om.metadata_typed_entry(om.metadata_typed_xmp_key(uri, "Tags[1]"), om.metadata_typed_text("blue")),
])
iim = doc.serialize_iptc_iim(max_output_bytes=1024)
```

`serialize_iptc_iim` returns the unwrapped IIM stream. With no datasets
it returns empty bytes. `serialize_icc_profile` requires a complete
[ICC profile](icc_authoring.md) and clears its profile ID. Both methods
accept a keyword-only `max_output_bytes` limit from one byte to 64 MiB.
The default is 64 MiB. A failed serialization raises an
exception without returning partial bytes.

Existing stores can use the same borrowed entry/value types through
`edit_metadata_typed(...)`. See [exact typed editing](editing.md#exact-typed-keys-056)
for occurrence selection, wire hints, complete candidate validation and limits.
The nine additional capture/environment native tags are included in the schema
checks; successful authoring does not infer that their values describe pixels.
