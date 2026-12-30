# Edit a camera position in an existing image

Use `edit_gps_position` for JPEG, PNG and TIFF bytes, or
`edit_gps_position_file` for paths. The editor changes the selected primary
EXIF GPS tags and can synchronize an existing embedded XMP location. It
preserves the encoded image, unrelated EXIF, other GPS fields and unrelated
XMP. It never reads or writes a sibling sidecar.

A prepared transfer can replace an entire JPEG APP1 segment or PNG chunk.
Use that workflow when the caller supplies the replacement metadata. For a
position update, start with the actual destination image so that its GPS
version, native byte order and unrelated entries remain available.

## Python

```python
import openmeta as om

options = dict(
    latitude_deg=38.7177288896667,
    longitude_deg=-9.1242616291111,
    second_decimals=7,
    altitude_above_sea_level_m=33.05,
    altitude_decimals=2,
    xmp_policy=om.GpsXmpPolicy.SyncExisting,
    max_file_bytes=128 * 1024**2,
    max_output_bytes=129 * 1024**2,
)
result = om.edit_gps_position_file("input.jpg", output_path="output.jpg", **options)
if not result.ok:
    raise RuntimeError(result.status_name, result.message)
print(result.changed, result.native_added, result.native_updated, result.xmp_updated)

# The same request can operate on immutable encoded bytes.
from pathlib import Path
updated, check = om.edit_gps_position_bytes(Path("output.jpg").read_bytes(), **options)
if not check.ok:
    raise RuntimeError(check.status_name, check.message)
assert not check.changed
document = om.read_bytes(updated)
```

Pass both coordinates and `second_decimals` together. Omit the altitude
arguments to keep the current altitude. To remove it, pass
`remove_altitude=True` without the altitude arguments. Use
`remove_position=True` to remove latitude and longitude together. At least
one action is required. Inconsistent keyword combinations raise `ValueError`.
Check the result for invalid numeric values, file errors, conflicts and size
limits. A failed bytes call returns empty bytes with its result.

The file call refuses to overwrite an existing file by default. To replace
the original, use the same input and output path and pass
`overwrite_output=True`. The caller must serialize competing access.
OpenMeta stages the complete image before publishing the result. An identical
same-path update skips publication. A different output path still receives a
byte-identical copy on success.

## C++

```cpp
#include <openmeta/gps_edit.h>

openmeta::GpsPositionEditResult
set_position(std::span<const std::byte> image, std::vector<std::byte>* output)
{
    openmeta::GpsPositionEdit edit;
    edit.position        = openmeta::GpsEditAction::Set;
    edit.latitude_deg    = 38.7177288896667;
    edit.longitude_deg   = -9.1242616291111;
    edit.second_decimals = 7;
    edit.altitude        = openmeta::GpsEditAction::Keep;
    edit.xmp_policy      = openmeta::GpsXmpPolicy::FailOnConflict;
    return openmeta::edit_gps_position(image, edit, output);
}
```

Check `result.ok()` before using the output. The input may refer to the
output vector. A failure leaves that vector unchanged. For files, call
`edit_gps_position_file(input_path, output_path, edit, overwrite_output)`.
The C++ and Python position APIs share experimental contract 1. Rebuild
consumers against matching headers and binaries within development ABI 4.

## Meaning and precision

- Supply signed degrees in the closed ranges −90 to 90 and −180 to 180.
  Negative latitude means south and negative longitude means west. The
  sign of zero determines the hemisphere. The caller supplies the actual
  camera position in the destination datum.
- Choose 0 through 7 fractional digits of an **arcsecond**. The editor
  rounds the binary64 input once, with ties to even, then splits it into
  degrees, minutes and reduced rational seconds. Carry can reach a pole or
  the antimeridian. At 7 digits the representation error is at most
  0.00000005 arcseconds per axis. This bound says nothing about sensor or
  reconstruction accuracy.
- Supply signed metres relative to sea level with 0 through 7 fractional
  digits of a metre. Convert ellipsoid heights or scene coordinates in the
  host. OpenMeta performs no geoid, unit or datum conversion. A reduced
  rational must fit two unsigned 32-bit integers.
- With no version, writing a position creates GPS 2.3.0.0. An existing
  supported version remains unchanged. Sea-level altitude uses native
  references 0 and 1 through GPS 2.3, and 2 and 3 for GPS 2.4. XMP keeps
  references 0 and 1. The editor rejects duplicate, malformed and unknown
  versions. Other GPS values, such as speed and direction, remain in place.

## Embedded XMP

| Policy | Effect on selected properties |
| --- | --- |
| `FailOnConflict` (default) | Accept absent or equivalent values. Refuse a disagreement or removal that would leave stale XMP. |
| `SyncExisting` | Replace or remove existing GPS properties while retaining unrelated XML bytes. Never create a packet or add missing properties. |
| `PreserveExisting` | Leave embedded XMP untouched, even when it disagrees with EXIF. |

The first two policies need Expat when an embedded packet must be checked.
They accept one UTF-8 packet with simple EXIF attributes or text elements
under the primary RDF description. Namespace URIs determine identity.
Setting a pair when only one member exists returns `XmpConflict`.
Duplicate or structured properties, DTDs, extended JPEG XMP and compressed
PNG XMP cannot be safely synchronized. A packet with no selected properties
does not trigger an XMP write.

## Results and limits

`native_added`, `native_updated`, `native_removed` and `native_unchanged`
count individual GPS tags, including a version tag when selected.
`xmp_updated`, `xmp_removed`, `xmp_unchanged` and `xmp_conflicts` count
existing properties or an incomplete pair. Counts on failure describe the
plan. Only a successful result reports the published byte count in
`output_size`. The `changed` flag compares the output bytes with the input.

- Native JPEG and PNG edits update a single classic TIFF payload. The
  standalone TIFF path also accepts BigTIFF. The editor rejects ambiguous
  EXIF, unsafe relocation of an opaque MakerNote, detected RAW layouts, MPF
  and recognized signed metadata. Supply ordinary images. This API does
  not validate compressed pixels, private offsets or signatures.
- The TIFF check follows the image page chain and SubIFDs. A rendered
  preview in the first directory cannot authorize a GPS edit over a CFA
  or LinearRaw directory. Recognized DNG and private RAW layouts also
  cause refusal. This test uses the byte layout. A filename extension
  or a camera brand alone cannot identify every proprietary RAW format.
- The editor limits JPEG and PNG scans to 4,096 metadata blocks and a
  selected carrier to 16 MiB. TIFF directory parsing limits each inspected
  directory to 4,096 entries and 16 MiB of payload. JPEG still has the
  smaller APP1 limit of 65,533 payload bytes including the identifier.
  The optional whole-file limits default to zero, which adds no file-size
  cap. Set both limits when the host needs a fixed input and output budget.
- A changed TIFF directory is appended to preserve existing offsets. A
  different edit can grow the file or reach the JPEG size limit. A repeat
  of the same position edit returns identical bytes. The writer clears
  superseded values when it can separate their storage from retained data.
  Shared ranges, other carriers and opaque records can still hold copies.
  Use a separate sanitization workflow before disclosing an image that
  contained sensitive coordinates.

Use [creation](creation.md) and [editing](editing.md) for exact DMS or
rational values, single-axis store edits, GPS time, direction, horizontal
error, datum and 35 mm equivalent focal length. See
[translation](translation.md) for explicit projection into native metadata.
