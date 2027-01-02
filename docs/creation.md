# Metadata Creation

## Create metadata by name (0.8.51)

Use `metadata_creation_tags()` in C++ or Python, or `metacreate --list`, to
discover the supported groups, aliases, value types, choices, lists and
language alternatives. The authoring list is smaller than the read registry.
A camera file can describe its compression, bit depth and pixel dimensions.
The named API leaves those facts to the image encoder.

```cpp
#include "openmeta/metadata_create_only.h"

const openmeta::MetadataAssignment fields[] = {
    { "IFD0:Artist", "A. Lee" },
    { "ExifIFD:ExposureCompensation", "-1/3" },
    { "IPTC:Keywords", "night" },
    { "IPTC:Keywords", "sky" },
    { "XMP-dc:Title-fr", "Le ciel" },
};
openmeta::MetaStore store;
const auto result = openmeta::create_named_metadata(fields, &store);
// Check result.ok() before reading the finalized store.
// On failure, result.failed_field is zero-based when an input is responsible.
```

The call borrows the input strings until it returns. It replaces the output
only on success. Names include their group by default. For an enum, use
a listed label or append `#` to the name for a numeric code. Repeat a list
field for each item. A localized XMP field defaults to `x-default`. PNG
text defaults to an empty language tag. Two assignments to one singleton,
including aliases, fail.

For signed coordinates and heights use `GPS:GPSLatitude=-33.75`,
`GPS:GPSLongitude=151.5` and `GPS:GPSAltitude=-8.5`. Creation adds the
reference fields. A capture time such as `2023:09:23 11:12:13.00450+09:00`
preserves the digits of the fraction and the UTC offset separately.
`Composite:ISO` derives the sensitivity fields for a high ISO value.
`ExifIFD:ISO` addresses the SHORT tag directly. Explicit companion fields
must agree with the derived values.

The default limits are 1,024 assignments and 8 MiB of names and values
combined. Each name can use up to 256 bytes and each value up to 1 MiB.
Callers can lower the field and aggregate limits. Native field limits and
schema validation still apply.

### Add missing fields to an existing image

Use `create_missing_metadata(input, fields, &output, options)` with the
original bytes of a JPEG, classic TIFF, PNG, still WebP, JP2 or PSD v1 file.
Supply an output vector. It can also own the input bytes.
OpenMeta checks the result by reading the edited bytes before it replaces the
vector. An unsupported layout, unreadable carrier or incomplete preservation
fails the request. XMP edits require Expat for readback. Rewriting a packet
updates its `x:xmptk` serializer label. OpenMeta verifies the original
properties, including creator fields, separately from this wrapper.
The report counts native entries, including companions.
`preserved` counts existing keys even when the requested value differs.
`rejected` counts withheld additions in a protected group. Check `ok()`
before using the counts. Repeating a completed request leaves the bytes
unchanged.

PNG and WebP accept EXIF and XMP together. A PNG request can also contain
native text. All changes succeed or fail together. The editor preserves
unselected chunks, pixel data and their order. For WebP, only the RIFF
length and the selected metadata flags can change outside the new chunks.
If the input has a single bare VP8 or VP8L frame, the first addition creates
a VP8X header from the frame dimensions and the VP8L alpha hint. Other
layouts need an existing VP8X header. Animated WebP is unsupported.

For JP2, provide a boxed file with the `jp2 ` major brand and matching
image header and codestream dimensions. OpenMeta writes EXIF and XMP in
UUID boxes. It verifies every unselected box in order, including unrelated
XML, unknown UUIDs and the compressed image. A bare codestream, JPH and
JPX are outside this named creation route.

In a GeoJP2 file the mapping UUID contains its own TIFF directory.
The general reader exposes that directory, including its geographic
keys. Named image edits read and change photographic EXIF separately.
For example, a map creator recorded as `Artist` does not occupy the
photograph's `IFD0:Artist` field. The map box must stay byte-identical.

PNG, WebP and JP2 have no native IIM route here. With `preferred`, an
unqualified `Keywords` selects `XMP-dc:Subject` and `Headline` selects
`XMP-photoshop:Headline`. Synchronization uses the supported EXIF and XMP
fields. An explicit `IPTC:Keywords` fails the complete request.

For an existing PSD v1 document, OpenMeta adds EXIF, XMP and native IIM
image resources. It keeps the header, color mode data, unrelated resources,
layers, masks and composite image intact. An IIM edit removes the stale
IPTC digest. Adding EXIF Orientation and editing PSB files are unsupported.

An unrelated named edit on the same PSD can retain the Camera Raw
`crs:AlreadyApplied` marker as a plain scalar `True` or `False`.
This does not apply Camera Raw settings. Other settings that would be
lost during an XMP rewrite still block the edit.

In addition to grayscale and RGB, the PSD v1 editor accepts single-channel
1-bit bitmaps with no color mode data and single-channel 8-bit indexed
images with a 768-byte palette. Both modes retain their original color
data and do not support ICC profile replacement.

```sh
metacreate --input photo.png --output copy.png PNG:Title=Lake IFD0:Artist=Lee XMP-dc:Title=Lake
metacreate --input photo.webp --output copy.webp --preferred Artist=Lee Keywords=lake
metacreate --input photo.jp2 --output copy.jp2 IFD0:Artist=Lee XMP-dc:Title=Lake
metacreate --input layers.psd --output copy.psd IFD0:Artist=Lee IPTC:Keywords=lake
```

For a named JPEG edit that selects only XMP, IPTC-IIM or comments,
OpenMeta leaves camera EXIF intact and skips the MakerNote decoder. The
outer EXIF must still be readable. Selecting EXIF directly or through a
synchronized peer requires full validation. In multi-picture JPEGs,
only the primary image size and secondary image offsets in the MPF index
may change. OpenMeta checks the updated index against the planned values
and requires identical image data through the end of the file.

For IPTC changes, OpenMeta compares the original Photoshop APP13 datasets
with the decoded values in order, including duplicates. It accepts an empty
IPTC slot and zero padding after complete datasets. It refuses unexplained
bytes or an attempt to move IPTC out of EXIF. A mixed APP13 can split
into separate markers. Other Photoshop resources keep their original bytes
and order. OpenMeta does not recalculate an existing Photoshop IPTC digest.
See [JPEG resource handling](canonical_serialization.md).

OpenMeta can populate a single standard JPEG APP1 XMP packet containing
an empty RDF document, optionally with one empty description. It checks
the XML structure and accepts only a recognized writable wrapper when
present. A zero decoded property count alone does not establish that a
packet is empty. Unknown content in an otherwise empty packet and
malformed XML still stop the edit. During serialization,
an empty standard list stays empty. An explicitly indexed empty item
remains one item. A nested resource can contain both simple fields and
arrays. For example, the version and tone curves of a Camera Raw look
stay under one `crs:Parameters` element.

OpenMeta retains the original RDF subject and supported frame properties
on the same JPEG. The reader recognizes both `rdf:about` and the older
`about` attribute on a description. Several descriptions of one subject
can share a single output description. If the subject URI is absent, the
writer emits `rdf:about=""` as specified in [XMP Part 1, section 7.4](https://github.com/adobe/XMP-Toolkit-SDK/blob/main/docs/XMPSpecificationPart1.pdf).
Conflicting subjects or properties that cannot be preserved stop the edit.
For instance, a top-level description with `ID` or `nodeID` needs its own
identity. OpenMeta refuses to rewrite that packet. It can still add a JPEG
comment while keeping the packet intact.

The library retains whitespace in `xmp:CreatorTool`, `exif:RelatedSoundFile`,
the TIFF make, model and software properties, and Dublin Core titles,
descriptions and rights statements, including translations. Retaining
existing frame values does not establish their accuracy.
Check the image header before using dimensions to allocate a buffer.

```python
import openmeta

fields = [("Artist", "A. Lee"), ("Headline", "Night sky"), ("Title", "Sky")]
document = openmeta.create_named_metadata(fields, preferred=True)
with open("photo.jpg", "rb") as image:
    edited, counts = openmeta.create_missing_metadata(
        image.read(), fields, preferred=True
    )
```

With `preferred`, an unqualified name uses EXIF, then IPTC-IIM, then XMP
in order of availability. The example selects IFD0 Artist, IPTC Headline
and XMP-dc Title. A qualified name always selects its specified group.
For compatibility, unqualified `DateCreated` still selects Photoshop XMP.
Use `IPTC:DateCreated` to select the IIM date.

`metacreate` accepts UTF-8 arguments. On Windows it converts the native
Unicode command line to UTF-8 for both filenames and metadata values.

```sh
metacreate --format exif --output photo.exif ExifIFD:ExposureTime=1/125
metacreate --format iptc --output photo.iim IPTC:Keywords=sky IPTC:Keywords=night
metacreate --format xmp --output photo.xmp XMP-dc:Title-fr=Ciel
metacreate --input photo.jpg --output copy.jpg --preferred 'Artist=A. Lee' Title=Sky
```

For each of these detached outputs, all assignments must belong to the
chosen family. EXIF output starts at the TIFF header. The command requires
a new path and leaves the input file alone.

#### Preserving existing XMP on a JPEG, JP2 or PSD

Some properties cannot survive a rewrite through one XMP naming profile.
Examples include a packet with both legacy and standard EXIF names and
a scalar `exif:ISOSpeedRatings`. For these packets and for certain
image-specific claims, OpenMeta locates the properties in the original
XML and rewrites only the selected top-level properties. For example,
adding a title can leave panorama dimensions, a motion photo reference
or a JP2 `tiff:Compression` value exactly as written. A JP2 XML box
that carries XMP becomes an XMP UUID box on output.

Some PSD v1 files store `exif:ColorSpace="-1"` in XMP. The normal
unsigned representation cannot express this spelling. An unrelated
edit can keep it in the original XML when it is the only value that
would otherwise be lost. OpenMeta checks the edited packet in the
Photoshop image resources before returning the document.

This preserves an existing statement on the same image. It does not
confirm that the statement agrees with the header or that referenced
data exists. Check the image and any auxiliary data before using those
values. This rule does not authorize creating those claims or carrying
them over to a different image.

To retain these XML ranges, the editor needs one complete, writable
UTF-8 packet with one RDF subject and unique top-level properties.
A read-only wrapper, ambiguous property, invalid byte after the XML
or unresolved extension link stops this edit. Ordinary packet replacement
can still serialize a new packet from the decoded fields. A single JPEG
packet must fit in 65,502 bytes. OpenMeta does not create an extension
to make room for a named edit.

#### Editing a JPEG with Extended XMP

Use the same field names for both packets. This command sets a rating
only if neither packet already contains one.

```sh
metacreate --input source.jpg --output copy.jpg XMP-xmp:Rating=4
```

OpenMeta requires one standard APP1 packet and one linked extension,
complete coverage of the declared byte range and a matching packet
identifier. A lowercase identifier works when the link and all chunk
headers use exactly the same spelling. The identifier does not establish
authenticity. Both UTF-8 packets must describe one RDF subject. An
`xpacket` wrapper must permit writing. Each
top-level property, identified by namespace URI and local name, must
occur only once. A duplicate root, orphan group, conflicting subject or
unreadable packet stops the XMP edit. A comment-only request leaves XMP
untouched.

The editor rewrites selected roots, including their list items or
localized values, and retains the other properties in their original
XML. New roots go into the standard packet when they fit. If the
standard packet would exceed 65,502 bytes, the edited roots can move
into the existing extension. The usual read and edit limits apply,
including the 64 MiB limit on preserved raw metadata.

A standard-only update copies the original extension segments in order.
Changing the extension rebuilds its identifier and APP1 segments.
Removing its last property also removes the link if the remaining
properties fit in the standard packet. OpenMeta refuses to drop a
packet if that would discard comments or other markup outside the
selected properties. It checks the physical
segments and reads the edited image before returning it. For creation
of a new linked pair during transfer, see the
[JPEG writer options](writer_target_contract.md).

### Edit named fields (0.8.65)

Use `edit_named_metadata` when the caller knows what may change. Select one
mode for the whole request. Every field must meet its precondition. A failed
request leaves the input and the caller's output unchanged, even for a batch
that mixes JPEG comments or PNG text with EXIF or XMP.

| Mode | Rule |
| --- | --- |
| `add` | Every selected group must be absent. Even an identical value counts as present. |
| `replace` | Every group must exist. Supply the complete new value or ordered list. |
| `remove` | Every group must exist. Specify its name once with an empty value in C++ and Python. |
| `append` | Supply repeatable fields only. Extend each list in order. A missing list starts empty. |

`create_missing_metadata` keeps its earlier behavior. It skips occupied
groups and can add the requested fields that are missing. The CLI uses
that behavior unless you pass `--edit`. Use a new output path. For `remove`,
pass bare names. JSON and CSV templates apply to the other modes.

```sh
metacreate --input photo.jpg --output credit.jpg --edit replace --synchronize IFD0:Artist=Lee
metacreate --input credit.jpg --output tagged.jpg --edit append IPTC:Keywords=night IPTC:Keywords=sky
metacreate --input tagged.jpg --output clean.jpg --edit remove JPEG:Comment
```

The C++ overloads accept either a finalized `MetaStore` or the encoded
bytes of any of the six image formats described above. The output can own
the input. Use encoded bytes for native JPEG and PNG text or for checks
against the image dimensions.

```cpp
#include "openmeta/metadata_named_editing.h"

openmeta::MetadataNamedEditResult add_keyword(std::vector<std::byte>& image)
{
    const openmeta::MetadataAssignment fields[] = { { "XMP-dc:Subject", "night" } };
    return openmeta::edit_named_metadata(
        image, openmeta::MetadataNamedEditMode::Append, fields, &image);
}
```

Python returns new image bytes and a count dictionary. The method on a
`Document` returns a new document. Read `entry.is_deleted` and `entry.is_dirty`
when iterating the raw entries. A removed store entry retains deletion intent
for a later transfer. Use the active values for display.

```python
edited, counts = openmeta.edit_named_metadata(
    image_bytes, [("XMP-dc:Subject", "night")], mode="append"
)
updated = document.edit_named_metadata(
    [("XMP-dc:Title-fr", "")], mode="remove"
)
```

- `added` and `removed` count native metadata entries, including generated
  companions. Each JPEG COM or PNG text chunk counts once. A replacement
  counts both sides. On failure, C++ reports zero counts and the zero-based
  `failed_field` when known. Python raises an exception.
- With `synchronize`, at least one participating peer must exist for `replace`
  or `remove`. A replacement supplies the new value for all supported peers.
  An append requires matching existing lists and copies their prefix into
  missing peers. A list that cannot fit a selected single-value field fails.
  Other language variants survive. On PNG, WebP and JP2, synchronization
  omits native IPTC-IIM.
- Timestamps own their offset and fractional seconds. Replace a date without
  those parts to clear old companions. Coordinates include their references.
  The ISO and composite image fields each form a group.
- To remove TIFF orientation, resolution, resolution units or spectral
  sensitivity, edit the encoded image. Ordinary transfer preparation does
  not propagate deletions of these fields from a donor store.
- When rebuilding embedded EXIF, OpenMeta preserves existing dimensions,
  orientation, color space and component information such as
  `YCbCrPositioning`. This applies only to the same image. The editor
  checks that the fields survive. It cannot certify their original values.
- Adding a missing IFD0 field such as `IFD0:Copyright` can leave padded
  MakerNote text in a still WebP or a UTF-8 `ImageDescription` in a PSD
  v1 TIFF ASCII field untouched. The PSD may also have a short `DateTime`.
  OpenMeta appends a directory and checks that only the first directory
  offset changed in the original TIFF bytes. WebP writes the TIFF payload
  without the optional six-byte `Exif` prefix. This path permits additions
  only. It cannot replace, remove or repair an existing EXIF field.
- Replace a structured XMP property with a complete record, including all
  existing children. To remove an array of records, name the whole property,
  such as `XMP-iptcExt:LocationShown`. Supply the same namespace and field
  declarations on every call for custom properties. Use the root names
  `ExifIFD:OECF` and `ExifIFD:SpatialFrequencyResponse` to remove these tables.
- An edit removes active metadata. Old bytes can remain in unreferenced
  storage, particularly in TIFF. Use a separate sanitization workflow when
  every copy must be erased. The host must synchronize access to objects
  that it shares across threads.

### Create an EXV sidecar

Use EXV when one file needs EXIF, IPTC IIM, XMP or JPEG comments together.
The following calls produce complete sidecars. They require no source photo.

```sh
metacreate --format exv --output photo.exv IFD0:Artist=Lee IPTC:Keywords=lake XMP-dc:Title=Lake JPEG:Comment=Proof
```

```cpp
std::vector<std::byte> sidecar;
const auto saved = openmeta::create_metadata_exv(fields, &sidecar);
// Publish sidecar only after saved.ok() succeeds.
```

```python
import openmeta as om

sidecar = om.create_metadata_exv([("IFD0:Artist", "Lee"), ("XMP-dc:Title", "Lake")])
```

EXV contains a signature, metadata segments and an end marker. It carries
no raster. Named input rules, request-local namespaces and serialization
limits apply. PNG text cannot be included. A failed request leaves the
C++ vector unchanged and creates no file in the CLI. Python raises a
`ValueError` for a rejected assignment. Use `--format exv` for creation
only. The image editor does not accept an EXV as its source.

Use [typed ICC authoring](icc_authoring.md) and `serialize_icc_profile`
for a standalone profile. That API validates the profile structure.
The host is responsible for the color data. Named EXV creation does not
include ICC profiles. MIE, VRD and DR4 output are not supported.

### Catalog and synchronized creation

Named creation uses contract 3. EXV support brings the create-only API to contract 4.
Discovery lists 385 primary names. Rebuild C++ clients with matching
headers and binaries after the change to `MetadataNamedOptions` on ABI 4.

| Group | Names | Coverage and limits |
| --- | ---: | --- |
| IFD0 | 11 | Camera, author, software, copyright, description, modification time, print resolution and presentation orientation. |
| ExifIFD | 101 | Exposure, sensitivity, lens, date, identity, rendering, sensors, comments, subject coordinates, processing history and capture measurements. |
| GPS | 31 | All native GPS fields except the automatically generated GPSVersionID. |
| Composite | 1 | Composite:ISO generates a sensitivity group. Grouped dates and signed GPS values use the native descriptors and aliases. |
| IPTC-IIM | 27 | The 20 descriptive, priority, location and editorial datasets, two date/time pairs, program, version and contact. |
| XMP | 193 | The 20 shared property families, dates, rights, identifiers, labels, ratings, people and the additional fields below. |
| JPEG | 1 | Ordered native comments in the primary image. |
| PNG | 20 | Descriptive text, collections and language variants in native text chunks. |

Use native units. `ShutterSpeedValue`, `ApertureValue` and
`MaxApertureValue` accept APEX values. `ExposureTime` accepts seconds.
`LensSpecification` takes four space- or comma-separated fractions or
decimals in minimum focal length, maximum focal length and corresponding
maximum aperture order. An unknown aperture may use `0/0`. Use `HH:MM:SS`
with an optional fraction for UTC GPS time, and `YYYY:MM:DD` for its date.
Supply speed, distance and direction references with their values. For
example, `GPS:GPSSpeedRef=K` and `GPS:GPSSpeed=4.5` mean 4.5 km/h.
GPS processing method and area information accept ASCII.
Use the typed API for already encoded data. A localized XMP property defaults to
`x-default`. URI inputs need an ASCII scheme and an absolute reference.

Set `MetadataNamedOptions::synchronize` or pass `synchronize=True` in Python
to reconcile supported native representations before publishing the store.
For example, this edit adds an author to EXIF, IPTC and XMP and a city to
IPTC and XMP.

```sh
metacreate --input photo.jpg --output tagged.jpg --synchronize IFD0:Artist=Lee IPTC:City=Rome
```

- Title, description, creator, subject and rights use
  [descriptive reconciliation](descriptive_reconciliation.md). The EXIF
  bridge handles description, a single creator and copyright. Localized
  siblings are retained. The other 15 editorial and location mappings use
  the IPTC/XMP translators.
- Content creation uses Photoshop DateCreated and IPTC DateCreated with
  optional TimeCreated. The date can have year, month or day precision.
- Digital creation time uses XMP CreateDate, EXIF DateTimeDigitized with
  companions and IPTC digital creation date/time. EXIF needs a full day
  and clock time. A fractional second cannot
  be represented in IPTC and causes refusal. Capture and modification time
  stay independent.
- Other names stay in the selected native group. Existing mismatched values,
  partial lists and contradictory input groups fail a synchronized edit.
  Disable synchronization for ordinary create-only preservation. In the
  CLI, use `--synchronize` with `--input` or `--format exv`.

### IIM dates, program and contact (0.8.70)

```sh
metacreate --format iptc --output session.iim \
  IPTC:DateCreated=2024-02-29 IPTC:TimeCreated=08:15:40+09:00 \
  IPTC:DigitalCreationDate=20240301 IPTC:DigitalCreationTime=120000Z \
  IPTC:OriginatingProgram=Studio IPTC:ProgramVersion=1.2 \
  'IPTC:Contact=Editorial desk' 'IPTC:Contact=Rights office'
```

The writer encodes each date as eight digits. Supply `YYYY`, `YYYY-MM`,
`YYYY-MM-DD`, the corresponding forms with colons, or `YYYYMMDD` with
zeroes for unknown month and day. A time requires a full day in the same
request. Order does not matter. Use `HH:MM:SS` or `HHMMSS` with an optional
`Z`, `±HH:MM` or `±HHMM` suffix. An omitted offset stays absent. `Z`
writes `+0000` and `-0000` keeps its sign. Fractions fail the request.
See [date translation](translation.md#native-iptc-creation-dates-to-xmp-0818)
for calendar and clock limits.

Replacing an IIM date without a time also clears its previous time.
Removing the date removes both members. You can remove a time alone
with synchronization off. With synchronization on, include the date in
the removal or replace the content date with a date-only value.

`OriginatingProgram`, `ProgramVersion` and each `Contact` allow 32, 10
and 128 encoded bytes respectively. Repeat `Contact` in the desired order.
These datasets have no exact portable XMP mapping. In particular, a contact
need not identify the creator. JPEG, classic TIFF and PSD v1 named edits
can store them in IIM. For cross-format transfers use `--loss-policy report`
to inspect omitted properties or `--loss-policy preserve` to stop if no
selected carrier retains them.

### Versioned EXIF and capture records

The 41 additional ExifIFD names in 0.8.64 write 24 native tags. For example, a document can identify the photographer separately from the
author. Supply both values explicitly.

```sh
metacreate --format exif --output camera.exif \
  IFD0:Artist=Lee ExifIFD:Photographer=Lee ExifIFD:ImageTitle=朝 \
  'ExifIFD:SubjectArea=300 200 40 20' ExifIFD:ExifVersion=0300
```

`ExifVersion` takes four digits. `FlashpixVersion` accepts `0100`.
An image can supply an existing version. A request cannot override it.
OpenMeta also refuses to add a version if doing so would reinterpret an
existing Unicode comment. The following checks apply regardless of field
order.

- EXIF 3 permits UTF-8 for the supported IFD0 description, camera, software,
  artist and scalar copyright fields and ExifIFD owner and lens text.
  `ImageTitle`, `Photographer`, `ImageEditor`, `CameraFirmware` and the three
  processing software names require version `0300` or later even for ASCII.
  Photographer and editor require IFD0 Artist. Firmware and processing
  software require IFD0 Software. An image may supply these companions.
- `UserComment` uses the ASCII identifier for ASCII text. For other text,
  the UNICODE identifier precedes UTF-8 in EXIF 3 or UTF-16LE with a byte
  order mark in older or unversioned EXIF. ExifTool 12.76 and 13.68 can
  display the EXIF 3 case as UTF-16. Use a Unicode XMP description when
  those readers must display the text. See the [encoding rules](translation.md#exif-text-and-version-metadata-059).
- Development and learning fields accept an explicit or inherited `0300`
  or `0310`. See the [published version discrepancy](exif_authoring_inventory.md).
  `DevelopmentType` takes the packed SHORT or the characteristic and factory
  setting as two numbers, each 1, 2 or 4. `DevelopmentTypeDescription` is
  always UTF-8. The three correction flags accept 0 or 1. `NoiseReduction`
  accepts 0 through 3. `LearningOptOutIn` takes usage and intention pairs.
  Start with usage 0, then use distinct usage codes from 1 through 4.
  Intentions range from 0 through 2. The writer counts the pairs.

`SubjectLocation` takes X and Y. `SubjectArea` takes X and Y for a point,
adds a diameter for a circle, or adds width and height for a rectangle.
Use space- or comma-separated unsigned 16-bit numbers. Coordinates start
at zero in the top left before orientation. Sizes must be positive. For
each axis the first pixel is the center minus half the size rounded down.
The entire area must fit the encoded image. For detached metadata the host
checks the right and bottom edges.

`CompositeImage` accepts codes 0 through 3 or a listed label. The count
pair is total followed by used. Code 3 requires both the count and the
exposure record. When a version is supplied it must be at least `0232`.
Submit the complete capture group in one request. Each measurement table
needs `Columns`, `Rows`, one `Names` value per column and one `Values`
fraction per cell in row order. Device settings use dimensions and
repeated strings. The [translation reference](translation.md) describes
the exposure summaries, fraction limits and device strings.

```sh
metacreate --format exif --output measurement.exif \
  ExifIFD:OECF/Columns=1 ExifIFD:OECF/Rows=2 ExifIFD:OECF/Names=Y \
  ExifIFD:OECF/Values=-3/2 ExifIFD:OECF/Values=1/2
```

### What the catalog excludes

The generator admits only reviewed group and tag pairs with compatible
types and counts. Run `python3 registry/tools/generate_named_creation.py --check`
after changing a standard registry, the validation schemas or IPTC mappings.
Generated tables are checked in. Normal library builds do not run the generator.

| Excluded or partial field | Reason |
| --- | --- |
| EXIF and GPS links, GPSVersionID | The serializer owns offsets. GPS creation supplies the version. |
| Width, height, bit depth, compression, channels, photometric/planar layout, ColorSpace, Gamma, FileSource, SceneType, CFAPattern | A name alone cannot establish the encoded image or color profile. |
| Interoperability fields and RelatedSoundFile | These describe another directory, image or file whose relationship needs validation. |
| RAW storage, calibration, private tags and MakerNotes | These depend on samples, camera layout, existing offsets or vendor semantics. |
| Other registry names, IPTC records, XMP schemas and structures | No reviewed conversion in this named interface. Use the appropriate typed or structured API where supported. |

The catalog test checks detached TIFF fields, IIM datasets, RDF containers,
JPEG markers and PNG chunks independently. It covers all names and aliases.
Image tests also check that replay leaves the output byte-identical.

### Native image text (0.8.59)

Always include the group for JPEG and PNG, even with `--preferred`. These
fields stay in their own containers. They do not generate equivalent EXIF,
IPTC or XMP fields. `create_named_metadata` can construct a detached store
with several families. Each file or encoder output must support every
requested family.

```sh
metacreate --input photo.jpg --output print.jpg JPEG:Comment=Proof IFD0:Artist=Lee
metacreate --input photo.png --output print.png PNG:Title=Sky PNG:Title-fr=Ciel
metacreate --format jpeg-com --output labels.com JPEG:Comment=Proof JPEG:Comment=Final
metacreate --format png-text --output labels.itxt PNG:Collection=Travel PNG:Collection=Summer
```

**JPEG.** `JPEG:Comment` and `File:Comment` select the same key. Each
assignment writes one UTF-8 COM payload of at most 65,533 bytes. JPEG has
no character-set flag for COM. A reader may interpret non-ASCII bytes
differently. Even an empty existing COM marker protects the complete ordered
list, including comments between scans of the primary image. A synchronized
request must match every existing payload byte for byte and in order.

**PNG.** New text uses uncompressed UTF-8 iTXt before the first IDAT.
Existing tEXt, zTXt and iTXt chunks stay in place, including translated
keywords and text after IDAT. Each exact wire keyword and language forms
one group. Language comparisons ignore ASCII case. `PNG:Title` and
`PNG:Title-fr` select different groups. The latter creates two store entries
for one chunk, the language followed by the text. `PNG:Collection` accepts
repeated values in order. Existing values protect the complete group.
Synchronization requires equal text in order for each occupied group.
OpenMeta checks framing and CRCs. It does not decode the pixels. A credential
carrier, unreadable text or an unsupported combination stops the edit.

| PNG name after `PNG:` | Keyword and input |
| --- | --- |
| Title, Author, Description, Copyright, Software, Disclaimer, Source, Comment, Collection | The keyword matches the name. |
| Warning | `PNGWarning` is an alias. Both write `Warning`. |
| CreationTime | `Creation Time` is the keyword and an alias. Prefer RFC 3339 text. |
| Artist, Document, Label, Make, Model, TimeStamp | The keyword matches the name. |
| CreateDate, ModDate | ISO dates use the same parser as named XMP dates. The wire keywords `create-date` and `modify-date` are aliases. The binary `tIME` chunk is outside this interface. |
| URL | Use an absolute URI. |

The detached formats contain complete markers or chunks with lengths and
PNG CRCs. The encoder supplies the image headers and pixels. Insert PNG
chunks before IDAT. Use `create_metadata_text_frames` in C++ or Python.

### Reusable JSON and CSV templates (0.8.59)

Parse once and reuse the ordered assignments for each image. The parser
checks the input structure. The selected creation call resolves the names,
types, options and target, just as it does for direct assignments.

```cpp
#include "openmeta/metadata_create_only.h"
#include "openmeta/metadata_template.h"

openmeta::MetadataTemplate fields;
const auto parsed = openmeta::parse_metadata_template(
    R"({"JPEG:Comment":["proof","summer"]})",
    openmeta::MetadataTemplateFormat::Json, &fields);
if (!parsed.ok())
    return 1;
std::vector<std::byte> markers;
const auto made = openmeta::create_metadata_text_frames(
    openmeta::ContainerFormat::Jpeg, fields.assignments(), &markers);
if (!made.ok())
    return 2;
```

The C++ template owns its text. A span borrowed from `assignments()` stays
valid across a move. Keep the new owner alive and do not replace its contents
while using the span. A failed parse leaves the previous template intact.
Python returns an immutable tuple of string pairs.

```python
import openmeta as om

table = "SourceFile,PNG:Title,PNG:Title-fr\nwest.png,Sky,Ciel\neast.png,Sea,Mer\n"
fields = om.parse_metadata_template(table, "csv", source_file="west.png")
chunks = om.create_metadata_text_frames(om.ContainerFormat.Png, fields)
document = om.create_named_metadata(fields)
```

```sh
metacreate --input west.png --output tagged.png --csv titles.csv --source-file west.png
metacreate --format xmp --output photo.xmp --json fields.json XMP-xmp:Rating=4
```

- JSON accepts one flat object or an array of objects. Each value is a
  string, a number or a nonempty array of strings. Numbers retain their
  original spelling. Use strings for exact fractions, leading zeroes and
  enum labels. A string array repeats the name in order. Duplicate keys,
  nested objects, booleans and null are rejected.
- CSV accepts the header `name,value` followed by pairs in order. Repeat
  rows for lists. A wide table instead uses distinct field names as headers
  with one record per row. Empty wide cells omit that assignment. An empty
  pair value or JSON string remains an explicit empty value and fails named
  creation. Quote a CSV cell that contains a comma, newline or double quote.
  Double an embedded quote.
- In a JSON object or a wide CSV table, `SourceFile` is an optional label.
  OpenMeta never opens or normalizes this label. Without a selector there
  must be one record. Otherwise exactly one record must match. The parser
  checks all records before returning the selection.
- Use UTF-8 with an optional initial BOM. The file limit is 16 MiB.
  Each record must fit the named creation limits. Parse diagnostics include
  a zero-based byte offset in the original source and a field index when
  available. Named creation indexes the expanded assignment list.
- The CLI accepts one `--json` or `--csv` file. Its assignments precede
  command-line fields regardless of option order. Direct fields cannot
  overwrite an imported singleton. The output path must be new.

### Structured and custom XMP (0.8.57)

Use qualified, case-sensitive paths for records. Replace each `[]` shown
in the catalog with a positive index. Start at `[1]` and leave no gaps
within a parent. You may submit records out of order. Repeat a list field
to add items in input order. Use `-fr` or another language suffix for an
alternative. The default language is `x-default`.

| Group | Names | What the fields describe |
| --- | ---: | --- |
| IPTC Core | 5 | Localized alt text and extended descriptions, intellectual genre, scene codes and subject codes. |
| IPTC Core | 8 | Creator address, city, region, postal code, country, work phone, email and URL. The short names and `CreatorContactInfo/Ci…` paths select the same fields. |
| IPTC Extension | 26 | One capture location and a list of depicted locations with localized names, two identifier lists, GPS fields and addresses. |
| PLUS and XMP Rights | 3 | Licensee names and IDs in an ordered list, plus a bag of owners. |
| IPTC Extension | 15 | Image regions, including boundaries, names, identifiers, roles and content types. |
| Metadata Working Group | 11 | Image dimensions, named regions, types, descriptions and normalized rectangular areas. |
| IPTC Extension | 62 | Events, organizations, AI source information, model and availability details, artwork, people, products, contributors, terms, registry entries and rights expressions. |
| PLUS | 29 | Release information, restrictions, copyright status, creators, suppliers, owners, licensor addresses and telephone pairs. |

#### IPTC Extension and PLUS records

OpenMeta 0.8.63 adds 80 XMP names across 35 properties. Each property in
section 11 of the [IPTC Photo Metadata Standard 2025.1](https://iptc.org/std/photometadata/specification/IPTC-PhotoMetadata-2025.1.html)
now has at least one named path. Use `metacreate --list` for the available
members. A property may have other members outside this catalog.

```sh
metacreate --format xmp --output exhibit.xmp \
  XMP-iptcExt:Event=Exhibition XMP-iptcExt:Event-de=Ausstellung \
  'XMP-iptcExt:ArtworkOrObject[1]/AOTitle=Bridge' \
  'XMP-iptcExt:ArtworkOrObject[1]/AOCreator=J. Lee' \
  'XMP-plus:Licensor[1]/LicensorName=Studio'
```

Supply a `CvTermId` URI in every `AboutCvTerm`, `Genre` and nested
`PersonCharacteristic` record. Contributors require `xmp:Identifier`.
A `RegistryId` needs both `RegOrgId` and `RegItemId`. A rights expression
needs `EncRightsExpr` or `LinkedRightsExpr` in its respective record.
Use an XMP date for `AODateCreated`. Repeat `AOCreator` and `AOCreatorId`
in matching order when both are available. The host checks vocabulary
membership, the content of rights expressions and the accuracy of claims.

The PLUS model and property release status, minor age disclosure and
data mining fields take complete vocabulary URIs, for example
`http://ns.useplus.org/ldf/vocab/MR-UMR`. Use at most three image
creators, copyright owners and licensors per list, and one image supplier.
For `Licensor` the writer follows the [PLUS XMP schema](https://ns.useplus.org/LDF/ldf-XMPSpecification)
and ExifTool and writes an ordered `rdf:Seq`. IPTC section 11.24 lists
`rdf:Bag` for the same property.

Use complete PLUS vocabulary URIs for `XMP-plus:CopyrightStatus` and
telephone types. Append `CS-PRO`, `CS-PUB` or `CS-UNK` for protected,
public domain or unknown status to `http://ns.useplus.org/ldf/vocab/`.
Each `Licensor[n]` can include `LicensorStreetAddress`,
`LicensorExtendedAddress`, `LicensorCity`, `LicensorRegion`,
`LicensorPostalCode` and `LicensorCountry`. Supply each telephone with
its type in the same record. Use suffix `1` or `2` on both fields.
The type URI ends in `work`, `home`, `cell`, `fax` or `pager`.

```sh
metacreate --format xmp --output license.xmp \
  XMP-plus:CopyrightStatus=http://ns.useplus.org/ldf/vocab/CS-PRO \
  'XMP-plus:Licensor[1]/LicensorCity=Paris' \
  'XMP-plus:Licensor[1]/LicensorTelephone1=+12025550101' \
  'XMP-plus:Licensor[1]/LicensorTelephoneType1=http://ns.useplus.org/ldf/vocab/work'
```

#### Core and location fields

Use `XMP-iptcCore:AltTextAccessibility` and `XMP-iptcCore:ExtDescrAccessibility`
with a language suffix for translations. Use plain text for
`XMP-iptcCore:IntellectualGenre`. Repeat `XMP-iptcCore:Scene` for each
six-digit code and `XMP-iptcCore:SubjectCode` for each eight-digit code.
OpenMeta checks the digit count and retains leading zeros. The caller
selects codes from the [IPTC scene](https://cv.iptc.org/newscodes/scene/)
and [legacy subject](https://cv.iptc.org/newscodes/subjectcode/) vocabularies.
These five names create XMP only.

For example, this command creates a contact record, a capture location,
two creators and two translations of the same rights statement.

```sh
metacreate --format xmp --output credits.xmp \
  XMP-iptcCore:CreatorWorkEmail=desk@example.org \
  'XMP-iptcExt:LocationCreated[1]/City=Paris' \
  XMP-dc:Creator=Lee XMP-dc:Creator=Kim \
  'XMP-dc:Rights=Editorial use' 'XMP-dc:Rights-fr=Usage editorial'
```

`LocationCreated` accepts only `[1]`. Use `LocationShown[1]`,
`LocationShown[2]` and so on for places depicted in the photograph.
Supply an absolute URI for each `LocationId`. A location `CountryCode`
takes two or three ASCII letters. The caller checks the assigned ISO code.
Both location records also accept repeated `xmp:Identifier` URIs in a
separate unordered list. Keep the `xmp:` and `exif:` prefixes on members.

```sh
metacreate --format xmp --output location.xmp \
  'XMP-iptcExt:LocationShown[1]/exif:GPSLatitude=12.25' \
  'XMP-iptcExt:LocationShown[1]/exif:GPSLongitude=-34.5' \
  'XMP-iptcExt:LocationShown[1]/exif:GPSAltitude=213/2' \
  'XMP-iptcExt:LocationShown[1]/exif:GPSAltitudeRef=0' \
  'XMP-iptcExt:LocationShown[1]/xmp:Identifier=urn:place:42'
```

Supply latitude with longitude, and altitude with its reference, in
the same record. Signed decimal degrees become exact XMP coordinates.
You can also supply XMP notation such as `12,15,0N` or `34,30W`.
Altitude takes nonnegative metres as a decimal or fraction. Use `0`
for above sea level or `1` for below it. The fields describe the selected
place. They do not set the camera GPS directory.

Transfer with `omit_gps` removes these GPS members. Names, addresses and
identifiers can still reveal a location. `omit_personal` removes PLUS
licensor, licensee, creator, supplier and copyright owner records, and IIM
contacts. It retains the copyright status. Review free text separately.

#### Regions and the target image

The [IPTC Photo Metadata Standard](https://iptc.org/std/photometadata/specification/IPTC-PhotoMetadata-2025.1.html)
defines coordinates on the stored image before display orientation. Each
`XMP-iptcExt:ImageRegion[n]` requires a `RegionBoundary`. Set `rbUnit` to
`relative` or `pixel`. Use nonnegative decimal values. Relative coordinates
range from 0 to 1.

| `rbShape` | Required fields |
| --- | --- |
| `rectangle` | `rbX` and `rbY` at the top left, positive `rbW` and `rbH`. The rectangle must fit. |
| `circle` | Center `rbX`, `rbY` and positive horizontal radius `rbRx`. The center and radius have independent limits. |
| `polygon` | One or more ordered `rbVertices[n]/rbX` and `rbVertices[n]/rbY` pairs. |

Each `rId` must be unique within the list. `Name`, `rRole[n]/Name` and
`rCtype[n]/Name` are localized. Repeat the corresponding
`xmp:Identifier` field for each term URI.

When an existing region also has localized fields in a custom namespace,
`PreserveCustom` keeps them separate from IPTC fields with the same local
name. `KnownPortableOnly` filters the custom fields. A matching local
name alone never makes a custom value an IPTC translation.

For `XMP-mwg-rs:Regions` set `AppliedToDimensions/stDim:w` and
`AppliedToDimensions/stDim:h` to positive integer dimensions and
`AppliedToDimensions/stDim:unit` to `pixel`. Give each `RegionList[n]`
an `Area` with `stArea:unit=normalized` and `stArea:x`, `stArea:y`,
`stArea:w` and `stArea:h`. Here `x` and `y` identify the **center**.
The area must fit the frame.

A detached packet cannot establish the actual image dimensions. During
create-only insertion, OpenMeta checks pixel bounds and applied dimensions
against the encoded canvas or primary TIFF directory. If it cannot confirm them,
it refuses the edit. A populated record or list protects the entire property.
This prevents a new member from being joined to a different person or place.
Use [structured editing](structured_xmp_editing.md) or the typed API to
change existing values.

#### Caller-defined fields

Declare custom fields in the same call. The namespace map goes from URI
to prefix in C++ and Python. The CLI spelling is `--xmp-namespace PREFIX=URI`
and `--xmp-field XMP-PREFIX:PATH=TYPE`. Names, namespace bindings and field
shapes last for this request only.

```cpp
#include "openmeta/metadata_named.h"

using namespace openmeta;
const XmpNamespacePrefix namespaces[] = { { "urn:example:lab", "lab" } };
const MetadataNamedXmpField schema[] = {
    { "XMP-lab:Session/Crew", XmpContainerKind::Seq },
    { "XMP-lab:Session/Crew[]/Name" },
    { "XMP-lab:Session/Crew[]/?rdf:type" },
};
const MetadataAssignment values[] = {
    { "XMP-lab:Session/Crew[1]/Name", "Lee" },
    { "XMP-lab:Session/Crew[1]/?rdf:type", "Lead" },
};
MetadataNamedOptions options;
options.xmp_namespaces = namespaces;
options.xmp_fields = schema;
MetaStore store;
const auto result = create_named_metadata(values, &store, options);
```

```python
import openmeta as om

namespaces = {"urn:example:lab": "lab"}
schema = {"XMP-lab:Session/Crew": "seq", "XMP-lab:Session/Crew[]/Name": "text"}
fields = [("XMP-lab:Session/Crew[1]/Name", "Lee")]
doc = om.create_named_metadata(fields, xmp_namespaces=namespaces, xmp_fields=schema)
packet, report = doc.dump_xmp_portable(
    include_existing_xmp=True,
    existing_namespace_policy=om.XmpExistingNamespacePolicy.PreserveCustom,
    preferred_prefixes=namespaces,
)
```

Use `text` (C++ `None`), `struct`, `seq`, `bag` or `lang_alt`.
Struct parents can be implicit. Declare a sequence or bag before using
`[]` for its record fields. Assign values to the leaves. Use a qualified
child such as `staff:Name` to select a second declared namespace. The
supported item qualifier is `?rdf:type`. Unused declarations emit nothing.
The writer identifies properties by URI. Pass preferred prefixes when you
need specific XML spellings. To read a custom tree back, set
`preserve_custom_xmp_structures=True` in Python or enable structured decoding
in C++.

A request accepts up to 64 custom namespaces and 1,024 field declarations.
Prefixes are at most 64 bytes and URIs at most 4,096 bytes. Field names
share the 256-byte assignment name limit. The 8 MiB input budget includes
prefixes, URIs and declaration names. The resulting tree must fit the
[structured XMP limits](structured_xmp_editing.md), including eight
expanded levels and 4,096 nodes. Invalid or overlapping declarations, a
reserved prefix, an undeclared field or an invalid last value fail the
whole transaction.

## Shared descriptive reconciliation (0.8.27)

The new C++ reconciliation contract 1 resolves five shared DC/IPTC fields and
an opt-in three-field EXIF bridge in one externally visible transaction.
Custom-XMP retention now reaches high-level snapshot and file helpers through
an explicit flag. Host authority, deletion, resource limits and destination
XMP precedence remain explicit. Use matching headers/binaries within unfrozen
ABI 4. See [descriptive reconciliation](descriptive_reconciliation.md).

`openmeta/metadata_creation.h` provides the first high-level Creation contract
for fresh metadata. A host supplies logical fields rather than EXIF tag IDs or
XMP namespace paths. OpenMeta validates the complete request and returns one
finalized `MetaStore` containing canonical portable-XMP entries.

The API is experimental and versioned by
`kMetadataCreationContractVersion == 3`.

## C++ Example

```cpp
#include "openmeta/metadata_creation.h"

#include <array>

const std::array fields = {
    openmeta::make_metadata_creation_text(
        openmeta::MetadataCreationFieldKind::Title, "Evening frame"),
    openmeta::make_metadata_creation_text(
        openmeta::MetadataCreationFieldKind::Creator, "Alice"),
    openmeta::make_metadata_creation_text(
        openmeta::MetadataCreationFieldKind::Keyword, "night"),
    openmeta::make_metadata_creation_u32(
        openmeta::MetadataCreationFieldKind::Orientation, 6),
    openmeta::make_metadata_creation_urational(
        openmeta::MetadataCreationFieldKind::ExposureTime, 1, 125),
};

openmeta::MetadataCreationRequest request;
request.fields = fields;

openmeta::MetaStore store;
const openmeta::MetadataCreationResult result =
    openmeta::create_metadata(request, &store);
if (result.status != openmeta::MetadataCreationStatus::Ok) {
    // result.failed_field_index identifies the rejected field when available.
}
```

The call is transactional. `store` is replaced only after every field has
passed validation and the new store has been finalized. An empty request
creates an empty finalized store.

## Current Field Mapping

| Logical field | Input type | Canonical portable-XMP property | Notes |
| --- | --- | --- | --- |
| `Title` | Text | `dc:title[x-default]` | Singleton language alternative |
| `Description` | Text | `dc:description[x-default]` | Singleton language alternative |
| `Creator` | Text | `dc:creator[n]` | Additive ordered sequence |
| `Keyword` | Text | `dc:subject[n]` | Additive unordered bag |
| `Copyright` | Text | `dc:rights[x-default]` | Singleton language alternative |
| `RightsUsageTerms` | Text | `xmpRights:UsageTerms[x-default]` | Singleton language alternative |
| `Credit` | Text | `photoshop:Credit` | Singleton |
| `Source` | Text | `photoshop:Source` | Singleton |
| `CreateDate` | Text | `xmp:CreateDate` | Validated partial date or full timestamp |
| `ModifyDate` | Text | `xmp:ModifyDate` | Validated partial date or full timestamp |
| `Rating` | Signed integer | `xmp:Rating` | `-1..5` |
| `Label` | Text | `xmp:Label` | Singleton |
| `CameraMake` | Text | `tiff:Make` | Singleton |
| `CameraModel` | Text | `tiff:Model` | Singleton |
| `Software` | Text | `xmp:CreatorTool` | Singleton |
| `DateTimeOriginal` | Text | `exif:DateTimeOriginal` | Validated partial date or full timestamp |
| `Orientation` | Unsigned integer | `tiff:Orientation` | EXIF orientation index `1..8` |
| `PixelWidth` | Unsigned integer | `exif:ExifImageWidth` | Must be nonzero |
| `PixelHeight` | Unsigned integer | `exif:ExifImageHeight` | Must be nonzero |
| `ColorSpace` | Unsigned integer | `exif:ColorSpace` | `1..65535` |
| `ExposureTime` | Unsigned rational | `exif:ExposureTime` | Nonzero numerator and denominator |
| `FNumber` | Unsigned rational | `exif:FNumber` | Nonzero numerator and denominator |
| `IsoSensitivity` | Unsigned integer | `exif:ISO` | Must be nonzero |
| `FocalLength` | Unsigned rational | `exif:FocalLength` | Nonzero numerator and denominator |
| `GpsLatitude`, `GpsLongitude` | Angle or exact coordinate text | `exif:GPSLatitude`, `exif:GPSLongitude` | Signed degrees or DMS with the matching hemisphere |
| `GpsAltitude` | Altitude | `exif:GPSAltitude`, `exif:GPSAltitudeRef` | Nonnegative rational metres with reference 0 or 1 |
| `GpsTimestamp` | Text | `exif:GPSTimeStamp` | Full date and time with UTC designator or numeric offset |
| `GpsImageDirection` | Direction | `exif:GPSImgDirection`, `exif:GPSImgDirectionRef` | Degrees in [0, 360) with `T` or `M` |
| `GpsHorizontalError` | Unsigned rational or exact text | `exif:GPSHPositioningError` | Metres |
| `GpsMapDatum` | Text | `exif:GPSMapDatum` | Printable ASCII |
| `FocalLengthIn35mmFilm` | Unsigned integer | `exif:FocalLengthIn35mmFilm` | 0 through 65535 mm. Zero means unknown |
| `LensMake` | Text | `exifEX:LensMake` | Lens manufacturer |
| `LensModel` | Text | `exifEX:LensModel` | Lens model |
| `SubjectDistance` | Unsigned rational | `exif:SubjectDistance` | Positive metres. Numerators 0 and UINT32_MAX are reserved |
| `DigitalSourceType` | Text | `Iptc4xmpExt:DigitalSourceType` | Canonical IPTC Digital Source Type URI |

See [the transfer editing guide](sphinx/transfer_editing.rst) for accepted
dates, time zones, EXIF translation and custom properties.

Creators and keywords may be repeated and retain request order. Every other
logical field is a singleton; duplicate singleton fields are rejected rather
than silently selecting a winner.

## GPS creation

Use `make_metadata_creation_angle(kind, degrees, second_decimals)` or
`make_metadata_creation_angle_dms(kind, degrees, minutes, numer, denom, hemisphere)`.
The exact DMS path accepts rational seconds with a finite decimal
representation that the translator can recover without rounding.
`make_metadata_creation_altitude(metres, decimals)` accepts signed sea-level
height. Its exact counterpart `make_metadata_creation_altitude_rational`
takes a magnitude numerator, denominator and reference. Direction uses
`make_metadata_creation_direction(numer, denom, reference)`. The Python
functions omit the `make_` prefix.

Altitude and direction each create two properties. `field_count` counts
requests and `entries_created` counts expanded entries. Hosts can work on
one axis in a store. Use [the position editor](gps_editing.md) to write a
complete position to an existing image. The logical focal length field
accepts the older `FocalLengthIn35mmFormat` name during editing. The portable
writer continues to serialize this compatibility name.

## Validation And Limits

Text must be non-empty valid UTF-8 containing only XML 1.0 character data.
The current hard maxima are:

- `1024` fields
- `1 MiB` of UTF-8 text per field
- `8 MiB` of UTF-8 text per request

`MetadataCreationRequest::limits` may lower but not raise these bounds. Supply valid XMP date strings for
`CreateDate` and `ModifyDate`. GPS timestamps use the stricter grammar of
the navigation translator.

Each result identifies its stable status and, when applicable, the rejected
field index. Creation uses no global state. Concurrent calls are safe when
each call has a distinct output store.

## Python

Python owns field text until the C++ request completes and uses the same C++
validation and mapping:

```python
import openmeta

K = openmeta.MetadataCreationFieldKind
document = openmeta.create_metadata([
    openmeta.metadata_creation_text(K.Title, "Evening frame"),
    openmeta.metadata_creation_text(K.Creator, "Alice"),
    openmeta.metadata_creation_u32(K.Orientation, 6),
    openmeta.metadata_creation_urational(K.ExposureTime, 1, 125),
])

packet, result = document.dump_xmp_portable(
    include_exif=False,
    include_iptc=False,
    include_existing_xmp=True,
)
```

Invalid requests raise `ValueError` with the C++ status and rejected field
index. The returned object is a normal `Document`: it can be queried, dumped,
or converted into a transfer snapshot.

```python
camera = openmeta.create_metadata([
    openmeta.metadata_creation_angle(K.GpsLatitude, 38.5, 7),
    openmeta.metadata_creation_angle_dms(K.GpsLongitude, 9, 7, 217, 8, "W"),
    openmeta.metadata_creation_altitude_rational(661, 20, 0),
    openmeta.metadata_creation_direction(91, 2, "M"),
    openmeta.metadata_creation_u32(K.FocalLengthIn35mmFilm, 50),
])
native = camera.translate_gps_metadata().translate_gps_navigation_metadata()
native = native.translate_capture_additional_metadata()
```

Use the matching transactional Editing API to modify these fields in an
existing finalized store. See [editing.md](editing.md).

## Scope And Safety

Creation writes canonical portable-XMP entries because that representation can
flow through the existing sidecar and transfer writers without requiring an
original file layout. Direct EXIF/IPTC projection is not implied by this API.
Use the explicit Translation steps for supported creation dates, common
technical and capture EXIF fields, and common descriptive IPTC fields; see
[translation.md](translation.md).

Image-dependent values such as dimensions, orientation, and color space must
describe the destination pixels. OpenMeta cannot infer them from an encoder
buffer. Do not copy those values from a differently sized, rotated, converted,
or color-transformed source image.

The logical-field API does not expose arbitrary custom properties, binary
values, or direct EXIF/IPTC construction. C++ and Python hosts that know exact keys and
types can use the transactional generic builder in
[generic_authoring.md](generic_authoring.md), including safe scalar/indexed
custom XMP. Full arbitrary RDF structures remain outside the current authoring scope.
ICC header/tag construction uses the C++ generic contract-2 API; see
[ICC authoring](icc_authoring.md).
