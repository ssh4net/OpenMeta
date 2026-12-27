# Explicit primary ICC carrier removal

Version 0.8.28 adds `remove_existing_icc` to the C++
`PrepareTransferRequest` and `PreparedTransferBundle`. It defaults to false.
For JPEG edits with ICC output enabled, preparation also sets this flag when
at least one native ICC entry was explicitly deleted and no active header
field or tag remains. Deleting only the tags while keeping header fields
still requires a valid replacement profile. An absent source profile or
disabled ICC output leaves the target alone unless the caller explicitly
requests removal.

## Request and scope

```cpp
openmeta::PrepareTransferRequest request;
request.target_format = openmeta::TransferTargetFormat::Jpeg;
request.remove_existing_icc = true;
// Prepare against the chosen source, then plan/apply an existing-target edit.
```

Removal suppresses source ICC output even when `include_icc_app2` is true.
Source entries and captured snapshots remain unchanged. Other source metadata
keeps its selected transfer policy. Check the preparation result before using
its bundle; legacy preparation can return a diagnostic bundle on failure.

Supported edits are the JPEG `ICC_PROFILE` APP2 chain, primary
TIFF/BigTIFF/DNG IFD0 tag 34675, and (since 0.8.32) active top-level PNG `iCCP`
and WebP `ICCP` chunks. Version 0.8.33 also supports JP2/JPH ICC-bearing
`jp2h/colr` methods 2 and 3. JP2/JPH removal is rejected unless another
non-ICC `colr` remains; OpenMeta does not invent a fallback color space.
Duplicate ICC chunks or boxes are all removed. WebP also clears
the VP8X ICC bit while preserving unrelated flags. PNG removal does not require
ICC decompression or zlib. The operation preserves image bytes and unrelated
metadata. It does not remove nested copies, JPEG data after SOS, or DNG
AsShot/Current profile tags. TIFF editing changes active references; historical,
unreferenced bytes can remain in the file.

Version 0.8.35 adds primary ICC removal for bounded still HEIF and AVIF item
graphs. The edit removes the primary item's associations to ICC `colr/prof`
and `colr/rICC` properties and retains profiles still referenced by other
items. Other color properties and media bytes are preserved. Read back the
primary item associations to verify removal because a container-level ICC
inventory can still report a retained shared profile. A file that relied on
the removed ICC profile can render differently under the decoder's remaining
color information. This edit supports one top-level image metadata graph in a
still image file. Competing metadata graphs and timed tracks are outside its
supported scope.

PNG preserves bytes after its first IEND as opaque trailing data. Removal
checks only active primary carriers; it does not erase historical or nested
profile bytes. RIFF sizes and WebP chunk padding remain valid.

An absent primary carrier can be a no-op. TIFF callers that allow this use
`PlanTiffEditOptions::require_updates=false`. Other requested edits and the
existing C2PA invalidation policy can still change output.

## Validation and consumers

Preparation rejects unsupported target families. A manually constructed bundle
that combines removal with an ICC payload or primary ICC route is invalid.
Fresh emission, adapter views, payload-only packages, codec and stable handoffs
reject the edit-only intent. For a new output that simply omits ICC, leave
removal false and disable ICC inclusion.

Use the existing edit-plan and exact package APIs to apply removal. Exact-output
package batches can be serialized, parsed and replayed without adding a removal
field to their wire format. The package writer and materializer check removal
against the virtual planned output after validating all chunk/box ranges and before
publication or writer callbacks. This also rejects a whole-source-copy plan
that would retain the ICC carrier. The check reads chunks without materializing
the whole output or adding a replay allocation. Its JPEG leading-header, TIFF IFD0,
PNG/WebP chunk, and JP2/JPH top-level/header scans have a 4,096-item ceiling;
excess reports `LimitExceeded`.

JPEG ICC removal uses the existing C2PA invalidation and exact binding paths.
Cryptographic signing and trust remain host responsibilities. No signing or
pixel/color-rendering guarantee is inferred from removing a profile.

## Compatibility

ABI 4 remains unfrozen. The removal extensions use the existing request and
bundle fields and the existing package wire versions. Rebuild with matching
headers and binaries. The request and bundle fields were introduced in 0.8.28.
Source snapshot wire 1 and existing package, patch and ICC serialization
contracts continue to apply. Explicit ICC removal is exposed through the C++
request. Existing Python operations retain their defaults.

See [ICC authoring](icc_authoring.md), [canonical serialization](canonical_serialization.md)
and [XMP synchronization policy](xmp_sync_policy.md).
