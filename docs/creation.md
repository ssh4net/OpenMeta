# Metadata Creation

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
