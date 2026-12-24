# Quick image information

Use `read_image_quick_info` to index photographs, filter by camera or lens,
or estimate thumbnail layout. It reads selected TIFF/EXIF values without
building a `MetaStore` or decoding pixels. This C++ API is experimental.

## Choose the read mode

| `QuickInfoMode` | What the reader does | Appropriate use |
| --- | --- | --- |
| `ExifOnly` (default) | Reads requested metadata. It can stop at the first JPEG EXIF segment. | Cataloging, search, approximate size and aspect ratio |
| `CheckHeader` | Also reads the native header when `Dimensions` is requested and supported. Keeps both results. | Detecting stale EXIF after an edit, choosing a thumbnail layout |
| `HeaderOnly` | Ignores the field mask and skips EXIF. Returns `Unsupported` without a supported native header reader. | Getting stored dimensions even when EXIF is missing or damaged |

**Never size a pixel buffer from these results alone.** A header check reads
the encoded canvas. It does not establish that the image can be decoded or
that a caller's output layout will fit. Even matching values can be wrong.

For example, a resized JPEG in the test corpus stores a 480 × 360 frame
but still reports 2272 × 1704 in EXIF. The draft returns 2272 × 1704.
`CheckHeader` returns both pairs, reports `Mismatch` and selects 480 × 360
for `dimensions()`.

## Scan many files

```cpp
#include <openmeta/image_quick_info.h>
#include <array>
#include <cstdio>
#include <span>

void catalog(std::span<const char* const> paths)
{
    using namespace openmeta;
    QuickInfoOptions options;
    options.fields = QuickInfoFields::Dimensions | QuickInfoFields::FocalLength;
    options.mode = QuickInfoMode::CheckHeader;

    std::array<std::byte, 4096> window;
    QuickInfoScratch scratch;
    scratch.read_window = window;

    for (const char* path : paths) {
        const QuickInfoResult r = read_image_quick_info(path, options, scratch);
        if (!r.ok()) {
            continue;  // Record r.status and r.input.code for diagnostics.
        }
        const ImageDimensions size = r.info.dimensions();
        if (size.valid()) {
            std::printf("%s  %u x %u", path, size.width, size.height);
            if (r.header_check == QuickHeaderCheck::Mismatch) {
                std::printf("  EXIF size differs");
            }
            if (!r.info.header_dimensions.valid()) {
                std::printf("  metadata estimate");
            }
            std::printf("\n");
        }
        if (has_quick_info_fields(r.info.present, QuickInfoFields::FocalLength)) {
            const QuickRational f = r.info.focal_length;
            std::printf("%s  %.1f mm\n", path,
                        static_cast<double>(f.numerator) / f.denominator);
        }
    }
}
```

The file overload opens one regular file per call. Hosts that already own
a handle can pass a [random-access source range](random_access_input.md)
instead. Keep the source immutable and use separate scratch per concurrent
call. The library starts no threads. Returned values remain valid after the
next read or after closing the file.

## Interpret the result

- Check `ok()` first. A failure leaves `info` empty. A successful read may
  still have **no** requested tags. Check individual bits of `info.present`.
  A group test requires every bit in the group. Zero can be a valid value,
  for example for flash or white balance.
- Duplicate requested tags return `Ambiguous`. A broken requested directory
  can return `Malformed`. If only the stored size matters, use `HeaderOnly`
  to skip those directories. A successful selective read says nothing about
  skipped metadata.
- `info.exif_dimensions` is the EXIF PixelXDimension/PixelYDimension pair.
  `info.ifd0_dimensions` is ImageWidth/ImageLength in the first directory.
  On a RAW file this can describe a preview. Neither identifies the sensor
  area or the dimensions of a processed RAW image.
- `info.header_dimensions` is the independently read stored canvas.
  `info.dimensions()` prefers that pair, then the EXIF pair, then IFD0.
  An invalid pair means unknown. No axes are mixed between sources.
- `header_check` is `Match` or `Mismatch` against the preferred complete
  metadata pair. `HeaderOnly` means the native size was read without a
  comparable pair. `Unavailable` means the requested comparison lacks a
  supported independent header. `NotRequested` means no check was requested.
  A mismatch is a successful read. Keep it visible in the catalog if useful.
- Dimensions are in stored orientation. For a displayed bounding box, swap
  width and height for EXIF orientations 5 through 8 only if the host applies
  that transform. Check the decoder's orientation policy before rotating.
- Select individual fields or combine `Camera` (make and model), `Lens`
  (make, model, focal length and 35 mm equivalent), `Exposure` (time,
  f-number, ISO, flash and white balance), `DateTimeOriginal`, `Orientation`,
  `Gps` and `Dimensions`. The default `All` includes GPS. Request only what
  the application needs. Focal length in millimetres, exposure in seconds
  and f-number retain their unsigned rational values. GPS uses signed
  decimal degrees. Camera time alone supplies no time zone.
- Zero focal lengths, f-numbers and exposure times are treated as missing.
  Some cameras store the 35 mm equivalent as a rational. The reader accepts
  it when the value is an exact whole number from 1 to 65535. GPS components
  may use signed rational storage, but magnitudes must be nonnegative and
  divisors positive. Hemisphere references supply the coordinate signs.
  ISO uses PhotographicSensitivity (0x8827) with ISOSpeed (0x8833) as a
  fallback when the former is missing or reports 65535. The reader skips
  orientations outside 1 through 8. Make and model strings hold up to
  127 bytes each plus a terminator. Overlong strings are omitted. Camera
  names may retain trailing spaces. Trim padding for display or search. Treat
  text as untrusted input and escape it before display or logging.
- This path has no XMP fallback, MakerNote interpretation, thumbnail search,
  RAW plane selection or complete metadata validation. For those workflows,
  use the relevant full metadata reader.

## Format coverage

| Input | EXIF source | Independent size check |
| --- | --- | --- |
| JPEG | Leading APP1 | Frame header through the first scan header |
| PNG | eXIf chunk | IHDR |
| WebP | EXIF chunk | VP8X canvas, VP8 or VP8L frame |
| Photoshop PSD v1 | Document EXIF resource 0x0422 | Document header |
| JP2 and compatible JPH containers | EXIF UUID or Exif box | JP2 image header |
| JPEG XL container | Exif box or Brotli-wrapped Exif | Unavailable |
| HEIF, HEIC, AVIF | Located EXIF item | Unavailable |
| Canon CR3 | Canon CMT directories | Unavailable |
| TIFF, BigTIFF, DNG, TIFF-based RAW including CR2, NEF, NRW, ARW, ORF, RW2 and PEF | IFD0 and requested EXIF/GPS directories | No independent header |
| Minolta MRW | TTW TIFF | Unavailable |
| Fujifilm RAF and Sigma X3F | First EXIF carrier in declared embedded ranges, possibly a preview | Unavailable |

Detection uses file bytes. RAW variants need a supported metadata layout.
The quick reader skips legacy PNG text entries named `Raw profile type exif`.
It also skips EXIF found only in an embedded JPEG preview of a Panasonic RW2.
CRW/CIFF native fields, EXR attributes, GIF, BMP, PNM and bare image
codestreams are outside this API. An EXIF item in a multi-image container
does not prove that the item describes the intended frame. Multiple
candidate EXIF items in an HEIF or AVIF file return `Ambiguous`.

## Bound the work

The default read-ahead window is 4 KiB. An optional caller window must hold
at least 1 KiB. Read-ahead can include adjacent image bytes or an entire
small file. Set `options.window_options.minimum_read_bytes = 0` for exact
views where practical. This can greatly increase the request count.

The default ceilings are 1,024 requests, 1 MiB total and 64 KiB per request.
Adjust `options.limits` for storage latency and metadata size. A zero ceiling
disables that limit. Inspect `result.input.requests_issued` and
`bytes_requested` for counted source reads. Direct memory views cost zero
requests. OS cache and physical disk traffic are outside these counters.
A limit failure is distinct from an absent tag.

Ordinary direct EXIF uses fixed storage. For multipart items, provide
`scratch.payload` for the assembled metadata. For compressed JPEG XL EXIF
also provide `scratch.compressed` for the compressed input. Brotli support
is optional and the decompressor may allocate internally. Insufficient
caller storage returns `ScratchTooSmall`. Use disjoint buffers. Box and
embedded scans hold up to 64 block descriptors and fail explicitly on
overflow.

## Before allocating or decoding

1. Ask the actual decoder for the selected image, frame, page or RAW plane
   and its output configuration. Confirm cropping, scaling, orientation,
   channel count, sample type, planar layout and row alignment.
2. Apply host limits to dimensions, pixels, planes, frames and total memory.
   Check every multiplication, addition and alignment operation for overflow
   before computing row strides and buffer sizes. Include temporary buffers.
3. Use the decoder's required output size and capacity contract. Keep the
   same file snapshot for inspection and decoding. If a path was reopened or
   the source changed, repeat the decoder checks on the current input.
4. Handle decoder failure even after a header match. A file may have a
   readable header and truncated or invalid compressed data.
