# Metadata Transfer Plan (Draft)

The [still-image transfer pair specification](design/metadata_transfer_pair_spec.md)
defines source and destination profiles, output metadata checks, and
implementation coverage estimates.

## Editing existing outputs

[The editing guide](sphinx/transfer_editing.rst) covers empty transfers,
repeated TIFF and DNG edits, preferred custom XMP prefixes and logical
lens, subject, source and timestamp fields. The changes use development
ABI 4 and require a rebuild of C++ callers.

## Camera fields in EXIF and XMP (0.8.50)

Use the [projection guide](sphinx/transfer_projection.rst) to check how
a transfer handles camera names, exposure fractions, dates, versions and
ordered lens fields. An existing packet can supply extra timestamp digits
that agree with the camera. Incompatible values remain in the loss report.

A transfer can correct the type of a unique camera sensitivity or FNumber
without changing its value. An unknown aperture, conflicting duplicates
or a misplaced interoperability link still require a decision from the
caller. Request omission details to see the field and reason.

## Private JPEG directories and structured EXIF (0.8.49)

Enable MakerNote decoding when the destination needs private directory
entries. Keep the raw note and the decoded entries from the same source.
A JPEG transfer can preserve two earlier Olympus values, share an Epson
comment with its private record and regenerate an independently stored
Kodak directory link. See the [JPEG editing guide](sphinx/transfer_editing.rst)
for the ownership checks and the cases that still need a caller decision.

For structured EXIF, keep rejecting malformed fields. Include a bounded
reason with the transfer refusal when the report has a matching detail.
An apparent match after swapping the dimensions of a CFA pattern does
not establish the byte order.

## Retained values across metadata routes (0.8.48)

Count a Nikon preview alias once with its original TIFF field when its
source record, type and value agree. Leave the actual owner subject to
the target image and privacy policies. Treat independent MakerNote records
and unverified compatibility values as separate inputs.

A copied Photoshop resource can account for decoded IPTC-IIM fields only
when the complete ordered sequence matches. Check the character set,
binary records and duplicate values as well as text. For portable XMP,
compare the winning caption, creators and keywords at their emitted
language and positions. Keep conflicts visible when both sources differ.

When the camera second agrees, the default policy can retain fractions
and offsets from the corresponding XMP camera field. Check the resulting
packet when a policy requires particular precision. A Flash code must agree
with all five structured fields before the group counts as equivalent.

## Projection reporting (0.8.47)

Choose `Preserve` when a value can survive on any selected output route.
For example, a JPEG can keep a UserComment in EXIF without an XMP equivalent.
`Strict` requires a mapping on every selected route. Both policies keep
the per-route counts and reject unplanned loss even with zero details.

The [projection guide](sphinx/transfer_projection.rst) covers the
`Exact` policy, primary image overrides, compacted array positions,
generated Standard XMP names and rational formatting. A selected
projection can preserve an item at a new position. Those items have
their own count, separate from omissions.

## Portable BMP and Netpbm transfer (0.8.43)

The existing raster supplies the facts for a BMP, PBM, PGM, PPM or PAM
sidecar. BMP V5 supports a separate RGB ICC resource edit. See the
[writer contract](writer_target_contract.md#bmp-and-netpbm).

EXR can supply capture fields to an existing DNG. Target RAW identity,
storage and calibrations retain their existing authority. The transfer
request can omit standard GPS and personal fields when preparing XMP,
EXIF and IIM. These options apply to generated carriers. The host still
chooses how to handle free text and unselected target resources.

## Existing PSD edits and portable capture transfer (0.8.42)

The PSD v1 destination accepts EXIF, XMP, IIM and ICC edits through the
[existing-document writer](writer_target_contract.md#photoshop-psd-v1).
Host-supplied raster facts must agree with the backing document. Rendered
exports keep destination color and omit the source MIME type, TIFF
directory offsets, interoperability directory and related-image claims.

JPEG, TIFF, PNG, WebP, JP2/JPH, JPEG XL, HEIC, AVIF and PSD preparation
can use [part 0 EXR metadata](sphinx/exr_metadata_contract.rst).
Portable XMP can fill missing description, creator and rights from primary
EXIF. Explicit XMP and mapped IPTC take priority. The
[pair matrix](design/metadata_transfer_pair_spec.md#current-pair-coverage)
separates direct file evidence from estimates based on other routes.

## RAW DNG edits and EXR/PSD source transfer (0.8.41)

Existing RAW DNG edits retain the backing mosaic or linear plane and its
native RAW metadata. File, snapshot and CLI edits validate explicit raster
facts against the primary RAW IFD. This includes DNGs with a preview IFD0
and a separate RAW SubIFD.

JPEG and TIFF preparation maps five typed EXR capture attributes from part 0.
Standalone PSD v1 uses its document image resources for EXIF, IPTC-IIM, XMP
and ICC. Rendered JPEG and TIFF retain their destination encoding and color.

## Direct HEIC and AVIF raster validation (0.8.40)

When hosts supply raster facts for an existing HEIC or AVIF, the file,
snapshot and CLI paths check the directly coded primary item before
publishing the edit. The coded image must agree with its associated
dimensions and pixel information. Stored dimensions precede the clean
aperture and orientation transforms. Unsupported profiles return a status
before output publication. Metadata-only edits without raster claims can
use the existing bounded item-graph writer.

The Camera RAW pair replay covers 18 combinations from NEF, ARW, and DNG.
It checks primary EXIF and XMP links, retained secondary metadata and color
properties, and decoded samples including alpha and 10-bit output. A separate
HEIC grid checks the metadata-only route. See the
[pair matrix](design/metadata_transfer_pair_spec.md#current-pair-coverage)
for the evaluated profiles.

## Boxed JPEG XL raster validation (0.8.39)

File, snapshot and CLI edits check explicit raster facts against the basic
JPEG XL codestream header before writing. The bounded still-image profile
checks stored dimensions, orientation, and gray or RGB sample facts with
optional full-resolution alpha. The edit preserves the encoded raster and its
orientation and color. EXIF and XMP edits remove dependent JPEG bitstream
reconstruction data.

The RAW to JPEG XL qualification compares selected capture fields, target
aliases, ICC and decoded pixels across 15 source/target combinations. See
the [pair matrix](design/metadata_transfer_pair_spec.md#current-pair-coverage)
for coverage and the still-image acceptance criteria.

## Boxed JP2 and JPH raster validation (0.8.38)

File, snapshot, and CLI edits with explicit raster facts check the box
header against the JPEG 2000 codestream before publishing output. The JP2
transfer target serves both JP2 and boxed JPH. The check uses the existing
target image specification in ABI 4. Boxed edits keep a single codestream
and select the primary image. Palette or component mapping supports dimension
checks. Sample checks require a direct component layout.

The encoded transfer suite covers capture fields from NEF, ARW, and DNG
across literal and UUID carriers. Compatible profile replacement uses the
boxed color specification and preserves eligible original TIFF ICC bytes.
See the [pair matrix](design/metadata_transfer_pair_spec.md#current-pair-coverage)
for the separate JP2 and JPH results and the next destination profiles.

## Encoded still-image raster validation (0.8.37)

File, snapshot, and CLI edits compare host raster claims with existing JPEG,
TIFF, PNG, and WebP images before publishing results. The PNG and WebP checks
cover still-image dimensions, stored sample count, depth, and unsigned sample
type. Rendered JPEG keeps frame-owned raster facts in the encoded frame and
uses the supplied values for portable XMP. This batch expands encoded pair
evidence with original NEF, ARW, and DNG metadata and their rendered previews.
ABI 4 and the existing transfer wire contracts are retained.

## Bounded standard LangAlt provider merge (0.8.34)

Direct languages under `dc:title`, `dc:description` and `dc:rights` can now be
merged across the three ordered XMP providers with an explicit opt-in request.
Per-language live values and dirty tombstones retain precedence without
weakening root deletion or incompatible-root ownership. Custom and standard
controls remain independent, defaults preserve 0.8.33 behavior, Python
positional calls remain compatible, ABI 4 remains unfrozen and wire versions
do not change. General RDF/MWG synchronization remains outside this bounded
step.

## Bounded Canon parity and PNG/WebP ICC removal (0.8.32)

CNCV/CMP1/CTBO positional interpretation and bounded AFInfo2 discovery share
the existing metadata lifecycle. AFInfo2 retains signed geometry and complete
masks with model-aware tail meanings, instead of scalar truncation. CCTP and
embedded-preview enrichment remain explicitly unqualified. A genuine original alternate-base AFInfo2
sample remains an evidence gap; synthetic controls are labelled separately.

PNG/WebP explicit primary ICC removal extends the existing edit intent and
exact package replay. No public layout or wire version changes. Remaining
carrier families require separate format-specific work; JXL ICC may be owned
by its codestream. General RDF/MWG synchronization remains the next main-plan
work area. OIIO/iRAW and C/Rust remain on hold; fuzzy search is lowest priority.

## Custom XMP provider precedence (0.8.29)

Version 0.8.29 adds complete-provider selection for explicitly declared custom
XMP roots, with per-provider validation and grouped file/snapshot/carrier checks.
ABI 4 remains unfrozen. General RDF/MWG synchronization and further ICC removal
scopes remain open. See [custom XMP provider precedence](xmp_provider_precedence.md).

## Primary ICC removal and DC collection merging (0.8.28)

Explicit primary ICC removal closes the JPEG/TIFF/DNG carrier deletion gap
without treating omission or last-tag deletion as removal. Complete DC creator
and subject collections follow source/destination provider precedence while
retaining edits and reconciliation that span provenance blocks. General MWG,
arbitrary-schema merging and broader ICC carrier removal remain open. See
[ICC removal](icc_removal.md) and [XMP policy](xmp_sync_policy.md). ABI 4 stays
unfrozen; downstream work remains on hold and fuzzy search stays last.


## Shared descriptive lifecycle (0.8.27)

Experimental C++ reconciliation contract 1 shares authority, deletion and bounds
across five DC/IPTC groups plus the opt-in IFD0 description/artist/copyright
bridge. Custom trees survive explicit high-level reader retention and source
reconciliation. Destination XMP precedence is orthogonal; select the complete
source first or retain source precedence for synchronized native output.
See [descriptive reconciliation](descriptive_reconciliation.md).

This closes a bounded shared-field lifecycle gap. General RDF and arbitrary
schema synchronization remain open. ICC construction is covered by 0.8.25;
explicit ICC carrier removal remains a next task. OIIO/iRAW work stays on hold
and fuzzy search stays last. ABI 4 remains unfrozen with matching headers/binaries.

## ICC authoring and serialization (0.8.25)

ICC authoring/editing contracts 2 and canonical ICC serialization contract 1
support fresh host-provided header/tag data, transactional exact-key changes,
checked measure/write, deterministic layout and existing ICC carrier paths.
Profile IDs clear by default; dirty deletion intent is retained before transfer
filtering. Clean transfer compatibility remains, with corrected fixed-point
illuminant encoding. ABI 4 and existing layouts are retained. Full RDF authoring
remains open; ICC class/tag/color semantics stay host-owned.
See [ICC lifecycle contract](icc_authoring.md) for shapes, limits and compatibility.

## Prepared IPTC patching (0.8.24)

Native IPTC-IIM now joins EXIF/XMP prepared patch contract 2: exact active
occurrences, raw fixed-shape values, all-family preflight and allocation-free
patch/replay after preparation. Host-owned framing carries patched payloads
through JPEG, TIFF and DNG; no container wrapper is added to the patch API.
ABI 4 remains unfrozen; matching 0.8.24 headers/binaries are required for the
appended IIM policy/status fields. See [canonical_patching.md](canonical_patching.md).
Full RDF authoring remains open; fresh ICC construction is covered by 0.8.25 above.

## Edited-snapshot C2PA context (0.8.23)

The explicit signing-context API prepares an edited source snapshot against
caller-supplied JPEG, boxed JXL or BMFF target bytes. It owns the complete
binding stream and existing external-signer handoff, reports metadata and
context failures separately, and validates the target again before staging.
Python exposes the same workflow with explicit raw-byte access. Preparation
and deferred validation allocate and honor the context and file-size budgets.
ABI 4 and the existing snapshot/package wire formats remain unchanged.
See [canonical_serialization.md](canonical_serialization.md).

Host signing, certificate trust and cryptographic verification remain external.
Full RDF authoring and fresh ICC construction remain separate gaps; prepared
IPTC patching is covered by 0.8.24 above. Downstream OIIO/iRAW work stays on hold; fuzzy search remains last.

## Canonical IPTC-IIM follow-up (0.8.15)

The public `serialize_iptc_iim()` v1 API closes target-neutral native IPTC output
for existing generic authoring, typed editing and XMP-to-IPTC translation.
JPEG/TIFF dataset rebuilds share its wire engine and retain opaque-carrier
fallback policy. Bounds and selected-entry errors are explicit; unknown binary
datasets and duplicate payloads remain representable. See
[canonical_serialization.md](canonical_serialization.md).

Version 0.8.16 closes resource-level JPEG IPTC replacement: affected Photoshop
streams are validated, all old IPTC records are replaced, and other records are
preserved byte for byte in per-source residual APP13 segments. Buffered/package
publication is transactional and C2PA binding includes the same residual bytes.

Version 0.8.17 adds materialized IPTC-to-XMP translation for the 20 flat groups,
with per-block charset validation, destination conflicts and one store transaction.
The portable writer retains its existing ASCII-only raw-byte projection.
Version 0.8.18 adds both native IPTC creation-date/time pairs to materialized XMP,
including year/month precision, explicit timezone absence and transactional conflicts.
Version 0.8.19 preserves that precision through reverse XMP-to-IPTC translation
and verifies removal of stale time fields by nonempty JPEG/TIFF payload replacement.
Version 0.8.20 adds explicit IPTC carrier removal after the last native dataset
is deleted. Omission and disabled IPTC output preserve the target. Active charset
and version records retain the carrier. See [canonical_serialization.md](canonical_serialization.md).
Full RDF authoring remains open; ICC construction is covered by 0.8.25 and prepared IPTC
patching is covered by 0.8.24 above.

Date: March 5, 2026

Related:
- [quick_start.md](quick_start.md)
- [host_integration.md](host_integration.md)
- [metadata_backend_matrix.md](metadata_backend_matrix.md)

## Goal

The transfer core is for metadata-only workflows:
- source: camera RAW and other supported inputs
- target: export-oriented container metadata
- scope: prepare once, then emit or edit many times

Pixel transcoding is out of scope.

## Design Rule

Transfer should not bottleneck high-throughput pipelines.

The core rule is:
- do the expensive work once during `prepare`
- reuse prebuilt metadata payloads during `compile` and `emit`
- keep per-frame work limited to optional time patching plus final container
  write calls

## Current Status

Current planning estimate for this lane: about `85-90%`.

Source-side readiness is already strong:
- tracked EXIF read gates are green on `HEIC/HEIF`, `CR3`, and mixed RAW corpora
- tracked MakerNote gates are green
- portable XMP gates are green
- EXR header interop gates are green

The main remaining work is now on the target side.

The first public write-side sync controls are also in place:
- generated XMP can explicitly suppress EXIF-derived projection
- generated XMP can explicitly suppress IPTC-derived projection
- `TransferProfile::safety` can distinguish compatible metadata
  repackage/recompression from rendered-image export, so callers can select a
  safe coarse policy without hand-picking individual tags
- prepared bundles record those resolved projection decisions alongside the
  existing preservation policies

Logical metadata edits are covered through preparation and typed backend
execution for JPEG, TIFF/DNG, JXL, WebP, PNG, JP2, HEIF,
AVIF, CR3, and EXR. The regression verifies an edited safe camera descriptor
reaches every target, while title, creator, and keyword edits reach every
XMP-capable target and replaced or removed values are not serialized again.
TIFF/DNG and EXR execution intentionally uses their typed writer or adapter
contracts rather than a generic byte stream. EXR does not embed XMP, so its
safe string-attribute projection is intentionally narrower than the
XMP-capable targets.

## Target Status Matrix

| Target | Status | Current shape | Main limits |
| --- | --- | --- | --- |
| JPEG | First-class | Prepared bundle, compiled emit, byte-writer emit, edit planning/apply, file helper, bounded JUMBF/C2PA staging | Not a full arbitrary metadata editor yet |
| TIFF | First-class | Prepared bundle, compiled emit, classic TIFF and BigTIFF edits, target-owned pages and SubIFDs, bounded EXIF/GPS/Interop merge, XMP carrier handling, file and streaming output | Independent images require separate selection and editing |
| DNG | First-class | Dedicated public target layered on the TIFF backend; prepared bundle, compiled emit, minimal `DNGVersion` synthesis when missing, bounded DNG preview/aux merge policy, read-backed file-helper roundtrip, and the same bounded `SubIFD`/preview-tail/interop preservation contract as TIFF | Not a full DNG-specific rewrite engine or broad DNG policy surface |
| PNG | Bounded but real | Prepared bundle, compiled emit, bounded chunk rewrite/edit, file-helper roundtrip | Not a general PNG chunk editor |
| WebP | Bounded but real | Prepared bundle, compiled emit, bounded chunk rewrite/edit, file-helper roundtrip | Not a general WebP chunk editor |
| JP2 | Bounded but real | Prepared bundle, compiled emit, bounded box rewrite/edit, file-helper roundtrip | `jp2h` synthesis is still out of scope |
| JXL | Bounded but real | Prepared bundle, compiled emit, bounded box rewrite/edit, file-helper roundtrip | Still narrower than JPEG/TIFF |
| HEIF / AVIF / CR3 | Bounded but real | Prepared bundle, compiled emit, direct prepared item/property payload byte-writer handoff, OpenMeta-managed BMFF item/property edit, constrained foreign-`meta` item merge/replacement/strip, compact `iloc` field normalization, managed item-ID remapping across `iref`/version-0 `grpl`/`ipma`, deterministic multi-`ipma` consolidation, plus bounded ICC property merge, file-helper roundtrip | Direct payload output is a host handoff rather than a standalone BMFF file; arbitrary foreign `meta` scene/property-graph rewrite is still unsupported |
| PSD | Bounded document edit | Prepare and edit EXIF, XMP, IPTC-IIM and ICC image resources in an existing PSD v1 | No fresh document creation, PSB or layer edits |
| EXR | Stable bounded host target | Prepared bundle, compiled emit, direct backend attribute emit, prepared-bundle to `ExrAdapterBatch` bridge, CLI/Python transfer surface | Host-emission only for the current roadmap; no OpenMeta file rewrite/edit path |

## What Is Already Implemented

### Core API

The shared transfer core already provides:
- `prepare_metadata_for_target(...)`
- `prepare_metadata_for_target_file(...)`
- `compile_prepared_transfer_execution(...)`
- `execute_prepared_transfer(...)`
- `execute_prepared_transfer_compiled(...)`
- `execute_prepared_transfer_file(...)`

This supports both:
- `prepare -> compile -> emit`
- `prepare -> compile -> patch -> emit/edit`

### Core Utility Layers

These support the public transfer flow:
- `TransferByteWriter`
- `SpanTransferByteWriter`
- prepared payload and package batch persistence
- adapter views for host integrations
- stable opaque prepared handoffs with allocation-free typed operation replay
- explicit time-patch support for fixed-width EXIF date/time fields
- transfer-policy decisions for MakerNote, JUMBF, C2PA, EXIF-to-XMP
  projection, and IPTC-to-XMP projection

### Current File-Helper Regression Coverage

OpenMeta now has explicit end-to-end read-backed transfer tests for:
- source JPEG -> JPEG edit/apply -> read-back
- source JPEG -> TIFF edit/apply -> read-back
- source JPEG -> DNG edit/apply -> read-back
- source JPEG -> TIFF edit/apply with bounded preview-page chain ->
  read-back
- source TIFF/BigTIFF with existing multi-page preview chain ->
  preserve all destination pages and their original storage
- source DNG-like TIFF with `subifd0` + `ifd1` -> TIFF edit/apply -> read-back
- source DNG-like TIFF with `subifd0` + `ifd1` -> BigTIFF edit/apply -> read-back
- source DNG-like TIFF with `subifd0` + `ifd1` -> DNG edit/apply -> read-back
- source TIFF/BigTIFF with existing `subifd0 -> next` auxiliary chain ->
  preserve the original auxiliary chain
- source JPEG -> PNG edit/apply -> read-back
- source JPEG -> WebP edit/apply -> read-back
- source JPEG -> JP2 edit/apply -> read-back
- source JPEG -> JXL edit/apply -> read-back
- source JPEG -> bounded HEIF edit/apply -> read-back
- source JPEG -> bounded AVIF edit/apply -> read-back
- source JPEG -> bounded CR3 edit/apply -> read-back
- source ICC -> bounded BMFF ICC property edit/apply -> read-back and
  external validation when local HEIF/AVIF/CR3 encoders can create usable
  targets
- direct BMFF package planning/writing for prepared metadata items and bounded
  ICC `colr/prof` property payloads, high-level byte-writer handoff with
  capacity preflight and item/property summaries, plus owned package replay for
  constrained foreign-`meta` graph merges
- source XMP -> bounded BMFF XMP item edit/apply -> read-back and external
  validation on configured HEIF/AVIF/CR3 targets where local tools expose the
  transferred XMP payload
- source EXIF -> bounded BMFF Exif item edit/apply -> explicit ExifTool
  reader-layout regression check on configured HEIF/AVIF/CR3 targets

That does not make all targets equally mature, but it does mean the transfer
core has real roundtrip regression gates across the primary supported export
families.

The primary writer family is also covered by a deterministic compatibility-dump
gate for JPEG, TIFF, DNG, PNG, WebP, JP2, JXL, and bounded HEIF, AVIF, and
CR3 item metadata edits. That gate
checks the prepared EXIF/XMP routes, edit/apply status, dual-write XMP
writeback summary, and decoded metadata dump for the managed source fields.
Additional compatibility-dump gates cover sidecar-only writeback with explicit
sidecar-base overrides and embedded-only writeback with destination-sidecar
cleanup through persisted output.

The focused in-tree transfer release gate is the custom target
`openmeta_gate_transfer_release`. Building it executes the selected unit and
smoke checks. Full CTest runs cover these checks once through the complete unit
suite and individual smoke registrations; aggregate gates are not CTest tests.

In a non-Python test tree it runs:
- `MetadataTransferApi.*`
- `MetadataReconcile*.*`
- `MetadataIccRemoval.*`
- `XmpArrayPrecedence.*`
- `XmpDump.*`
- `ExrAdapter.*`
- `DngSdkAdapter.*`
- `openmeta_cli_metatransfer_smoke`
- `openmeta_cli_metatransfer_image_usability`

In a Python-enabled test tree it also runs:
- `openmeta_python_transfer_probe_smoke`
- `openmeta_python_metatransfer_edit_smoke`

The external image-usability gate can use optional configured HEIF, AVIF, and
CR3 target files via CMake cache paths when local tools cannot create those
formats. Configured BMFF targets exercise ICC property, XMP item, MakerNote,
and EXIF image-property transfer/read-back routes. For real configured targets,
the gate infers target-owned image dimensions, channel count, bit depth, sample
format, and photometric layout before transfer, so OpenMeta does not write the
synthetic fixture geometry into the destination metadata. ExifTool is used when
available for BMFF EXIF/XMP/ICC reader compatibility checks.

## Per-Target Notes

### JPEG

Strongest current target.

Implemented:
- EXIF as APP1
- ordinary APP1 XMP and opt-in linked Extended XMP for larger portable packets
- ICC as APP2
- IPTC as APP13
- edit planning and apply
- byte-writer emit
- bounded JUMBF/C2PA staging

### TIFF

Also a first-class target.

Implemented:
- EXIF, XMP, ICC, and IPTC transfer
- edit planning and apply
- classic-TIFF and BigTIFF rewrite support
- preservation of target page and SubIFD chains on plain TIFF edits
- primary metadata selection that keeps donor palettes, JPEG tables, private
  image data, GeoTIFF fields and DNG declarations out of the target IFD
- removal of shared references to a replaced primary XMP packet while
  retaining independent page packets
- preservation of a target `InteropIFD` when an incoming `ExifIFD` omits it
- target-owned image-dependent metadata filtering across prepared transfer:
  EXIF/XMP image dimensions, channel/layout fields, source-local storage
  offsets, color-space aliases, and similar source image-buffer facts are
  omitted before packaging metadata for JPEG, TIFF/DNG, PNG, WebP, JP2, JXL,
  BMFF-family targets, and EXR string attributes. Host writers that change
  pixels must provide target image buffer specs and target-correct values
  instead of relying on copied source image properties. C++ callers can set
  `PrepareTransferRequest::target_image_spec` to inject target dimensions,
  orientation, samples-per-pixel, bit depth, sample format, photometric
  interpretation, planar configuration, compression, and EXIF color space after
  source image-layout fields have been filtered. The Python binding and both
  command-line transfer wrappers now expose the same target image spec surface
  for file-helper integration tests.
- rendered-output safety mode: `TransferProfile::safety =
  TransferSafetyMode::RenderedImage` additionally drops source raw color
  calibration, profile/gain tables, raw digests/storage identifiers,
  linearization/crop/correction metadata, vendor RAW
  geometry/color/correction/thermal/computational/private/stitch fields,
  camera raw settings XMP, source ICC profiles, MakerNotes, and non-C2PA JUMBF
  data. It is intended for RAW-to-rendered or otherwise pixel-changing exports
  where host code must provide target-correct color/profile data.
- concept-level BMFF diagnostics treat `tiled_image.configuration` as
  source-container-bound: compatible-file mode can keep the evidence, while
  rendered-image mode reports `drop.tiled_image_configuration`. This diagnostic
  does not authorize copying source `tilC` bytes into a rewritten destination
  item graph.
- safety regression coverage now checks both sides of that boundary:
  compatible-file mode keeps serializable source RAW/camera-specific metadata,
  while rendered-image mode drops the same source-specific data and injects
  host-provided target dimensions, channel count, bit depth, sample format,
  photometric interpretation, and orientation.
- current writer limits still apply after safety filtering: some compatible
  source metadata can be retained in the decoded `MetaStore` and audit, but
  may not yet serialize through every target writer path. Adobe DNG XMP
  properties (`dng:*`) are now emitted by the portable XMP writer when retained
  by compatible-file safety. The remaining writer gap is mainly reconstructed
  vendor-private MakerNote sub-IFDs and unknown/custom XMP namespaces that do
  not have a declared portable writer contract. OpenMeta preserves the raw
  `ExifIFD:MakerNote` payload when it is present, but decoded-only vendor
  MakerNote sub-IFD fields are reported as non-serializable and are not used to
  synthesize a new MakerNote blob.
- bounded DNG-style merge policy in the file-helper path:
  source-supplied preview/aux front structures replace the target front
  structures, while existing target page tails and trailing auxiliary
  children are preserved
- file-based helper flow
- streaming edit output

### DNG

Implemented as a dedicated public target on top of the TIFF backend.

Implemented:
- EXIF, XMP, ICC, and IPTC transfer through the TIFF-family backend
- read-backed file-helper roundtrip for JPEG-source and DNG-like-source input
- minimal `DNGVersion` synthesis when the source metadata lacks it
- explicit public target modes:
  - `ExistingTarget`
  - `TemplateTarget`
  - `MinimalFreshScaffold`
- bounded preview-page chain rewrite/merge
- bounded raw-image `SubIFD` rewrite/merge
- preservation of existing target DNG core tags when a non-DNG source is
  merged into an existing DNG target
- preserved downstream page tails and downstream auxiliary tails
- preserved trailing existing auxiliary children when only the front subset
  is replaced
- bounded `ExifIFD` replacement that preserves an existing target
  `InteropIFD` when the source replacement omits its own interop child

Current limits:
- still a bounded DNG policy layer, not a full DNG-specific rewrite engine
- broader arbitrary nested-IFD graph rewrite is still out of scope
- in the file-helper path, `ExistingTarget` and `TemplateTarget` now require
  an explicit target path; only `MinimalFreshScaffold` keeps the metadata-only
  prepare/emit path available without a backing DNG container

Optional host bridge:
- When OpenMeta is built with `OPENMETA_WITH_DNG_SDK_ADAPTER=ON` and a
  `dng_sdk` package is discoverable, `openmeta/dng_sdk_adapter.h` exposes a
  bounded Adobe DNG SDK bridge for:
  - applying prepared OpenMeta DNG bundles onto `dng_negative`
  - updating an existing `dng_stream` via the SDK's metadata-update path
  - a direct file-helper for `source file -> existing DNG file` in-place
    update
  - a matching direct Python binding over that file-helper
  - a thin CLI wrapper via `metatransfer --update-dng-sdk-file`
- This adapter is optional. Core `Dng` transfer support remains available
  without the Adobe SDK.
- The OpenMeta build must use a C++ runtime/standard library compatible with
  the discovered `dng_sdk` package.
- Public automated CI intentionally excludes this SDK-backed lane because the
  Adobe DNG SDK is not part of the public dependency/distribution story.
  Treat it as a maintainer or release-validation path rather than a default
  GitHub Actions requirement.

### PNG

Implemented as a bounded chunk target:
- `eXIf`
- XMP `iTXt`
- `iCCP`
- bounded rewrite/edit for managed metadata chunks

### WebP

Implemented as a bounded RIFF metadata target:
- `EXIF`
- `XMP `
- `ICCP`
- bounded `C2PA`
- bounded rewrite/edit for managed metadata chunks
- `EXIF` chunk payloads use direct TIFF bytes, without the JPEG APP1
  `Exif\0\0` preamble

### JP2

Implemented as a bounded box target:
- `Exif`
- `xml `
- bounded `jp2h` / `colr`
- bounded rewrite/edit for top-level managed metadata
- replacement of managed `colr` in an existing `jp2h`

### JXL

Implemented as a bounded box target:
- `Exif`
- `xml `
- bounded `jumb`
- bounded `c2pa`
- encoder ICC handoff
- bounded box-based edit path

### HEIF / AVIF / CR3

Implemented as a bounded BMFF target family:
- `bmff:item-exif`
- `bmff:item-xmp`
- bounded `bmff:item-jumb`
- bounded `bmff:item-c2pa`
- bounded `bmff:property-colr-icc`
- bounded OpenMeta-managed metadata-only `meta` rewrite path
- CR3 camera records are read-only. An XMP-only replacement must fit the
  original UUID reservation. It preserves CTBO, track offsets and all other
  bytes. CR3 layouts without camera records or an XMP UUID retain the
  metadata-only append and EOF replacement path. The offset guard also
  recognizes CR3 major and compatible brands under another BMFF target.
- HEIF and AVIF edits reclaim retired item storage, update absolute and
  relative item locations, and rebase supported movie chunk tables.
  Privacy edits require a decision for each enabled destination carrier.
  See the [writer contract](writer_target_contract.md#heif--avif--cr3)
  for the supported layouts and refusal cases.
- constrained foreign top-level `meta` item merge for parseable `iinf`,
  `iloc` version 0/1/2, `pitm`, optional single `idat`, and primary-item `cdsc`
  references
- bounded 32-bit item-id insertion for foreign item graphs, including
  automatic `iloc` version 2 upgrade when an otherwise supported `iloc`
  version 0/1 graph exhausts the 16-bit item-id space
- inserted metadata item records keep `iloc` construction method 0 and use
  absolute file-offset extents for broad reader compatibility
- compact valid `iloc` graphs with an omitted zero extent-offset field or
  narrow offset/length fields are normalized to explicit 32-bit fields when
  metadata insertion requires representable absolute offsets and lengths;
  omitted extent lengths remain unsupported because their source-to-end
  semantics cannot be preserved safely while the graph grows
- retained foreign item locations support construction method 0 file offsets
  and construction method 1 `idat` extents with data reference index 0 or an
  explicitly self-contained version-0 `dinf`/`dref` `url ` or `urn ` entry
- retained construction method 2 item-reference extents are supported when
  `iref` `iloc` references are parseable by explicit extent index or reference
  order and referenced items are also retained with supported local locations;
  referenced method-0/1 targets may use data reference index 0 or an explicitly
  self-contained `dinf`/`dref` entry, validated before graph rewriting;
  missing references, removed referenced items, non-self-contained data
  references, and other construction methods fail safely
- since 0.6.2, a retained method-2 item may reference one further method-2
  item, ending at method 0 or 1. The new nested form requires explicit nonzero
  lengths and checked logical slices within the referenced item, plus bounded
  terminal file/idat ranges. Cycles, a third method-2 level, missing/removed
  targets and unsupported references reject before output. Nested validation
  has a shared limit of 2^20 lookup and extent visits; exhaustion returns
  `LimitExceeded` before output. No complete item is materialized.
  Ordered `iloc` references retain repeated target IDs so explicit and implicit
  extent indices continue to select the same source slices.
  Since 0.8.1, retained `dimg` references also preserve every target occurrence
  in source order, including repeated grid or overlay inputs. Managed endpoint
  replacement preserves that sequence after remapping. Removing an input of a
  retained `dimg` source rejects before output; removing the source drops its
  whole relation. Other relation types keep their existing deduplication and
  stale-reference cleanup. This is bounded graph preservation, not scene editing.
  Resizing `meta` also rebases method-0 file offsets with a validated
  self-contained nonzero data-reference index.
- unambiguous one-old-to-one-new managed Exif, XMP, JUMBF, and C2PA item
  replacement remaps retained `iref` endpoints, version-0 `grpl` item-group
  members, and `ipma` item associations; strip and ambiguous replacement paths
  remove references to deleted managed item IDs instead of leaving them stale
- multiple valid foreign `ipma` boxes are validated and merged by item ID into
  one consolidated table in first-seen source order; repeated property
  associations are deduplicated while preserving an essential bit asserted by
  any source table
- rebuilt foreign `iloc` graphs compact foldable self-contained base offsets to
  a zero-width base-offset field when safe
- bounded foreign top-level `meta` ICC property merge by replacing prior ICC
  `colr/prof` and `colr/rICC` properties, remapping `ipma`, and associating the
  transferred `colr/prof` property with the primary item and any retained item
  that previously referenced a replaced ICC property while preserving the prior
  essential association bit
- bounded foreign top-level `meta` XMP replacement and strip support for
  parseable item graphs that satisfy the same primary-item contract
- fail-safe rejection for unsupported foreign top-level `meta` shapes and
  broader BMFF item/property graph rewrite shapes outside the bounded contract

### EXR

Implemented today as a bounded first-class target:
- `prepare_metadata_for_target(...)`
- `prepare_metadata_for_target_file(...)`
- `compile_prepared_transfer_execution(...)`
- `emit_prepared_bundle_exr(...)`
- `emit_prepared_transfer_compiled(...)`
- public CLI/Python `--target-exr` transfer surface

It still keeps the older integration bridge:
- `build_exr_attribute_batch(...)`
- `build_exr_attribute_part_spans(...)`
- `build_exr_attribute_part_views(...)`
- `replay_exr_attribute_batch(...)`

The transfer lane now also exposes:
- `build_prepared_exr_attribute_batch(...)`
- `build_exr_attribute_batch_from_file(...)`
- Python `build_exr_attribute_batch_from_file(...)` for direct file-to-batch
  host-side inspection without going through the generic transfer probe
- Python helper wrappers:
  `openmeta.python.probe_exr_attribute_batch(...)` and
  `openmeta.python.get_exr_attribute_batch(...)`

That keeps EXR host integrations on the transfer path: callers can prepare one
`TransferTargetFormat::Exr` bundle, then materialize a native
`ExrAdapterBatch` without re-projecting from the source `MetaStore`.

See [the camera projection guide](sphinx/transfer_projection.rst) for the
two typed modes, per-part native authoring and transfer loss policy. Flat
text remains the default. The host owns the EXR file and receives either
representation through `ExrTransferEmitter` or an adapter batch.

Important user use case to keep visible:
- A tile/region streaming EXR writer may know some metadata only after all
  pixel chunks are written, for example `total_compute_time`.
- The practical fast path for that use case is not a general variable-length
  header rewrite. It is a fixed-size reservation/patch contract: declare a
  fixed-width attribute, such as a `double`, before opening the EXR writer,
  write pixel chunks normally, then patch only the reserved value bytes after
  close.
- OpenMeta does not expose that late-bound EXR patch plan. The current product
  decision keeps EXR file ownership in the host writer; a future bounded
  fixed-size patch helper requires a concrete host contract and remains
  separate from general OpenMeta file rewriting.

## Transfer Policies

The public transfer contract now models five policy subjects:
- MakerNote
- JUMBF
- C2PA
- XMP EXIF projection
- XMP IPTC projection

Each uses explicit `TransferPolicyAction` values:
- `Keep`
- `Drop`
- `Invalidate`
- `Rewrite`

Prepared bundles also record the resolved policy decisions and reasons so
callers do not have to infer behavior from warning text alone.

For the XMP projection subjects, the current public knobs are intentionally
simple:
- EXIF-derived properties can be mirrored into generated XMP or suppressed
- IPTC-derived properties can be mirrored into generated XMP or suppressed
- generated portable XMP can choose how existing decoded XMP conflicts with
  generated EXIF/IPTC mappings

This gives callers stable write-side control over the most important projection
behavior without forcing them to reverse-engineer the transfer output.

## Write-Side Sync Controls

OpenMeta now has a bounded public sync-policy layer for generated XMP.

Current controls:
- `xmp_project_exif`
- `xmp_project_iptc`
- `xmp_existing_namespace_policy`
  - `KnownPortableOnly`
  - `PreserveCustom`
- `xmp_conflict_policy`
- `xmp_existing_sidecar_mode` on the file-read/prepare path:
  - `Ignore`
  - `MergeIfPresent`
- `xmp_existing_sidecar_precedence` on the file-read/prepare path:
  - `SidecarWins`
  - `SourceWins`
- `xmp_existing_destination_embedded_mode` on the file-read/prepare and
  file-helper execution paths:
  - `Ignore`
  - `MergeIfPresent`
- `xmp_existing_destination_embedded_precedence` on the file-read/prepare and
  file-helper execution paths:
  - `DestinationWins`
  - `SourceWins`
- `xmp_writeback_mode` on the file-helper execution path:
  - `EmbeddedOnly`
  - `SidecarOnly`
  - `EmbeddedAndSidecar`
- `xmp_destination_embedded_mode` on the file-helper execution path:
  - `PreserveExisting`
  - `StripExisting`
- CLI:
  - `--xmp-include-existing-sidecar`
  - `--xmp-existing-sidecar-precedence <sidecar_wins|source_wins>`
  - `--xmp-include-existing-destination-embedded`
  - `--xmp-existing-destination-embedded-precedence <destination_wins|source_wins>`
  - `--xmp-no-exif-projection`
  - `--xmp-no-iptc-projection`
  - `--xmp-conflict-policy <current|existing_wins|generated_wins>`
  - `--xmp-writeback <embedded|sidecar|embedded_and_sidecar>`
  - `--xmp-destination-embedded <preserve_existing|strip_existing>`
  - `--xmp-destination-sidecar <preserve_existing|strip_existing>`

Current bounded writeback contract:

| `xmp_writeback_mode` | Edited file | Sibling `.xmp` | Default cleanup behavior |
| --- | --- | --- | --- |
| `EmbeddedOnly` | Keep generated XMP in the managed embedded carrier | No generated sidecar output | Preserve any existing sibling `.xmp` unless `xmp_destination_sidecar_mode=StripExisting` |
| `SidecarOnly` | Suppress generated embedded XMP carriers | Return generated sidecar output | Preserve existing embedded XMP unless `xmp_destination_embedded_mode=StripExisting` |
| `EmbeddedAndSidecar` | Keep generated XMP in the managed embedded carrier | Return the same generated XMP as sibling `.xmp` output | No sidecar cleanup path is requested |

Current behavior:
- existing XMP can still be included independently
- EXIF payload emission stays independent from EXIF-to-XMP projection
- IPTC native carrier emission stays independent from IPTC-to-XMP projection
- portable generated XMP can keep the historical mixed order, prefer existing
  decoded XMP, or prefer generated EXIF/IPTC mappings when the same portable
  property would collide
- existing sibling `.xmp` sidecars from the destination path can be merged
  into generated portable XMP before transfer packaging when explicitly
  requested
- that sidecar merge path now has explicit precedence against source-embedded
  existing XMP instead of relying on implicit decode order
- existing embedded XMP from the destination file can also be merged into
  generated portable XMP on the file-read/prepare path and on the file-helper
  path when explicitly requested
- that destination-embedded merge path has its own explicit precedence
  against source-embedded existing XMP instead of relying on implicit decode
  order
- targets without a native IPTC carrier can project IPTC into XMP when
  both XMP output and IPTC projection are enabled. Disabling XMP prevents
  fallback packets. The property report identifies requested IPTC datasets
  with no output route.
- file-helper export can now strip prepared embedded XMP blocks and return
  canonical sidecar output guidance instead
- file-helper export can also keep generated embedded XMP while emitting the
  same generated packet as a sibling `.xmp` sidecar
- the public `metatransfer` CLI and Python transfer wrapper can now persist
  that generated XMP as a sibling `.xmp` sidecar when sidecar or dual-write
  XMP writeback is selected
- the public `metatransfer` CLI and Python transfer wrapper now also expose
  the bounded destination-embedded merge and precedence controls directly
- sidecar-only writeback now has an explicit destination embedded-XMP policy:
  - preserve existing embedded XMP by default
  - strip existing embedded XMP for `jpeg`, `tiff`, `png`, `webp`, `jp2`,
    and `jxl`
- embedded-only writeback now has an explicit destination sidecar policy:
  - preserve an existing sibling `.xmp` by default
  - strip an existing sibling `.xmp` when explicitly requested
- the C++ API now also has a bounded persistence helper for
  `execute_prepared_transfer_file(...)` results, so applications can write the
  edited file, write the generated `.xmp` sidecar, and remove a stale sibling
  `.xmp` without reimplementing wrapper-side file logic
- the Python binding now exposes the same persistence path through
  `transfer_file(...)` and `unsafe_transfer_file(...)`, and the public Python
  wrapper uses that core helper instead of maintaining its own sidecar write
  and cleanup implementation
- the Python binding now also exposes the reusable decoded-source path through
  `read_transfer_source_snapshot_file(...)`,
  `read_transfer_source_snapshot_bytes(...)`,
  `Document.build_transfer_source_snapshot()`, and
  `transfer_snapshot_probe(...)` / `transfer_snapshot_file(...)`
- public API regression coverage now asserts dual-write roundtrip and
  persistence behavior across `jpeg`, `tiff`, `dng`, `png`, `webp`, `jp2`,
  `jxl`, `heif`, `avif`, and `cr3`

This is deliberately narrower than a full sync engine. It does not yet define:
- full EXIF vs XMP precedence rules
- MWG-style reconciliation
- full destination embedded-vs-sidecar reconciliation policy beyond the
  current bounded merge, precedence, carrier-mode, and strip rules
- namespace-wide deduplication and normalization rules beyond the current
  generated-XMP path

## Time Patch Plan

As of 0.8.55, preparation records the fixed-width EXIF locations and the
portable XMP values generated from them. This covers `DateTime`,
`DateTimeOriginal`, `DateTimeDigitized`, `SubSecTime*`, `OffsetTime*`,
`GpsDateStamp` and `GpsTimeStamp`. A batch updates the linked locations
together. Existing independent XMP values keep their own precedence.

Use high-level text input for GPS time in `HH:MM:SS` form with an optional
decimal fraction and `Z`. Byte-oriented APIs take three TIFF RATIONALs in
payload byte order. A change that requires different formatting, a new
width or an Extended XMP digest needs preparation again. See the
[prepared handoff contract](prepared_transfer_handoff.md) for replay.

## Main Blockers

### 1. General edit UX

OpenMeta still does not present one fully mature, general-purpose metadata
editor across all formats. The current transfer core is real, but still more
bounded than ExifTool or Exiv2.

### 2. Broader EXIF / IPTC / XMP sync policy

This remains one of the biggest product gaps for writer adoption, even though
the first public projection controls now exist.

Missing pieces include:
- broader portable mappings beyond the current bounded generated set
- reverse and direct-family projection for arbitrary user edits
- semantic reconciliation beyond explicit property-order conflict handling
- broader namespace reconciliation behavior beyond the current bounded
  custom-namespace preservation control

### 3. MakerNote-safe rewrite expectations

Read parity is strong, but broad rewrite guarantees for vendor metadata are not
yet at the level of mature editing tools. The generic trust boundary is now
explicit: decoded-only fields are not serialized, `Keep` means unverified
opaque byte carry-forward, and unavailable `Rewrite` fails closed to `Drop`.
The generic public audit reports that nested-offset relocation, vendor checksum
repair, semantic validation, and raw-carrier passthrough are unavailable. The
vendor-layout audit distinguishes canonical Nikon type 1 notes, whose offsets
depend on the outer TIFF, from type 3 notes with an embedded TIFF at byte 10.
It also recognizes bounded Canon raw-IFD payloads when Canon source-make
evidence is present and reports that their offset basis requires the original
source-container context. Bounded Nikon validation can prove that a type 3
embedded TIFF's standard directory/value offsets remain inside the opaque
payload; it does not prove vendor-private binary offsets, checksum validity, or
semantic readability.

Since 0.5.14, both audits count raw payloads only at `exififd:0x927C`, and
Canon classification uses camera-make evidence only from `ifd0:0x010F`.
Same-numbered tags in other IFDs do not establish raw-payload availability or
vendor layout. Deleted entries do not contribute evidence. Decoded vendor
sub-IFDs retain their separate, non-serializable classification.

Preserving a destination MakerNote while editing unrelated target metadata is a
different operation from moving a source MakerNote into newly serialized EXIF.
The former can retain the target's established layout; the latter may invalidate
outer-TIFF-relative offsets even when the `0x927C` payload bytes are unchanged.
For JPEG output, 0.8.44 can reconstruct verified Olympus and OM System
child directories beyond a declared note using the original records and
their typed values. It preserves confirmed Kodak and Ricoh value tails.
The readers also recognize specific packed Canon, Panasonic, Leica, FLIR
and Ricoh layouts. They keep repeated Olympus FE directories separate.
The callback reader checks for an embedded TIFF header before it guesses
the position of a generic directory. Inspect `complete()` and the decode
status independently when using that reader.

Preparation warns about missing directories and recognized unreadable
external references in older Olympus and Epson notes. The writer reserves
only proven external values. It leaves out earlier TIFF directory bytes
even if a private record points to them. JPEG transfer reconstructs the
four-row Kodak DCS directory only when the reader linked all four values
to the original `0x8290` record. Other DCS layouts still require review.

The Nikon type 3 audit follows PreviewIFD (`0x0011`) from the embedded
TIFF header. It checks the directory and the `0x0201` and `0x0202` range
inside the declared note. An incomplete range leaves the layout unverified.
The check does not decode preview pixels or validate vendor checksums.
JPEG and TIFF tests compare the original note bytes and read back the
nested preview after repacking. Other private offsets still need review
before a writer can safely relocate them.

### 4. EXR scope

The architectural decision is complete for the current roadmap: EXR remains a
stable bounded host-emission target plus bridge helpers. OpenMeta will not add
a general EXR file rewrite path. Late-bound fixed-width values remain a
host-writer concern unless a concrete reusable patch contract is proposed.

## Recommended Next Priorities

1. Keep transfer ahead of further read-breadth work.
2. Stabilize the current target family:
   - JPEG
   - TIFF
   - PNG
   - WebP
   - JP2
   - JXL
   - bounded BMFF
3. Decide how deep EXR should go beyond the current bounded target.
4. Add more transfer-focused roundtrip and compare gates where they improve
   confidence for adopters.
5. Add an explicit EXIF / IPTC / XMP sync policy.

## Three-Phase Writer Confidence Roadmap

This is the public roadmap for closing the main read/transfer/write gaps
against mature metadata tools without expanding the project scope into full
pixel editing or unbounded arbitrary metadata editing.

### Working Rule

For the current milestone:
- do not add broad new read families before the current writer target family is
  stable
- every new writer behavior should ship with explicit roundtrip and compare
  gates
- prefer one documented bounded contract per target over format-specific hidden
  behavior

### Phase 1: Writer Confidence Baseline

Goal:
- restore a fully green public tree
- make current bounded writer behavior explicit and regression-gated
- remove adoption risk caused by ambiguous sync and preservation behavior

Cross-cutting deliverables:
- fix all public unit and regression failures before adding further writer
  breadth
- publish one explicit EXIF / IPTC / XMP writeback policy for:
  - source-embedded vs destination-embedded precedence
  - source-embedded vs destination-sidecar precedence
  - canonical generated-XMP writeback rules
  - namespace preservation and canonicalization rules
- add compare-backed release validation for the current primary target family
- document unmanaged-metadata preservation rules for each writer target

Exit criteria:
- public test tree is green
- public release gates cover read-back plus compare-style validation for the
  primary target family
- writer-side XMP behavior is explicit instead of implementation-defined

### Phase 2: Stable First-Class Writer Set

Goal:
- make the current target family feel consistent across C++, CLI, and Python
- raise bounded edit paths into stable first-class writer contracts
- improve rewrite safety for vendor metadata without claiming full arbitrary
  edit parity

Cross-cutting deliverables:
- one stable user-facing edit/transfer surface across C++, CLI, and Python
- one policy surface for MakerNote, JUMBF, C2PA, EXIF projection, IPTC
  projection, and XMP carrier behavior
- stronger rewrite guarantees for preserve-vs-replace behavior on existing
  target metadata
- compare and roundtrip gates promoted from smoke coverage into release-facing
  validation for the first-class target family

Exit criteria:
- the first-class target family has documented write guarantees and matching
  regression gates
- major host surfaces expose the same bounded policy controls
- target maturity differences are reduced to known documented limits instead of
  accidental behavior

### Phase 3: Deeper Parity and Read-Depth Follow-Through

Goal:
- close the most visible remaining competitor gaps after the primary writer
  contract is stable
- deepen read semantics only where they materially improve writer confidence or
  interop parity

Cross-cutting deliverables:
- deeper modern-container semantics where current bounded projections are too
  small for parity workflows
- long-tail read-depth work for formats that still rely mainly on embedded-TIFF
  follow paths
- broader compare gates for newer target families and long-tail metadata
  structures

Exit criteria:
- remaining gaps are mostly strategic out-of-scope items rather than missing
  baseline format behavior
- OpenMeta can defend a clear public answer for which targets are first-class,
  bounded, or read-only

### Per-Target Deliverables

| Target family | Phase 1 deliverable | Phase 2 deliverable | Phase 3 follow-up |
| --- | --- | --- | --- |
| JPEG | Lock explicit sync/writeback defaults for APP1/APP2/APP13, add compare-backed read-back gates for edit/apply, and document unmanaged-marker preservation | Promote JPEG from strongest target to reference writer contract for other backends, including clearer preserve/replace guarantees for existing metadata carriers | Expand parity coverage for more mixed metadata bundles and signed/unsigned JUMBF handoff workflows where still bounded |
| TIFF | Lock rewrite guarantees for root IFD, `ExifIFD`, preview-page chains, and target `SubIFD` preservation; add compare-backed roundtrip gates for classic TIFF and BigTIFF | Raise current bounded rewrite behavior into a stable first-class contract, including clearer preserve/replace rules for existing auxiliary chains and downstream tails | Broaden nested-IFD graph handling only where it improves practical export parity without claiming arbitrary graph rewrite |
| DNG | Lock explicit behavior for `ExistingTarget`, `TemplateTarget`, and `MinimalFreshScaffold`; add compare-backed roundtrip gates for `DNGVersion`, preview chains, and raw `SubIFD` merge behavior | Stabilize the DNG policy layer so hosts can rely on predictable preserve/merge behavior without the Adobe SDK path | Decide whether any additional DNG-specific rewrite depth is worth public contract expansion beyond the TIFF-derived bounded model |
| PNG | Lock chunk replacement rules for `eXIf`, XMP `iTXt`, and `iCCP`; add compare-backed roundtrip gates for embedded-only, sidecar-only, and dual-carrier XMP flows where applicable | Promote the current bounded chunk path into a stable managed-metadata editor with explicit preservation rules for unrelated chunks | Add deeper parity only if compare workflows show recurring gaps against major tools |
| WebP | Lock replacement rules for `EXIF`, `XMP `, `ICCP`, and bounded `C2PA`; add compare-backed roundtrip gates | Promote the current bounded RIFF metadata path into a stable managed-metadata editor with explicit preservation guarantees for unrelated chunks | Extend only where public parity data shows material gaps for common WebP metadata workflows |
| JP2 | Lock top-level managed-box rewrite rules and `colr` replacement behavior; add compare-backed roundtrip gates | Promote bounded box rewrite into a stable JP2 metadata contract with explicit preserve/replace guarantees for unmanaged boxes | Revisit `jp2h` synthesis only if it becomes necessary for common export parity |
| JXL | Lock current box rewrite rules for `Exif`, `xml `, `jumb`, bounded `c2pa`, and encoder-side ICC handoff; add compare-backed roundtrip gates for edit/apply paths | Promote JXL from bounded but real to a stable first-class metadata target with explicit unmanaged-box preservation rules and clearer encoder/file-edit split | Add more `brob` realtype coverage only after the current direct and bounded compressed routes are stable |
| HEIF / AVIF / CR3 | Lock the bounded metadata-only `meta` edit contract, item/property preservation rules, and compare-backed roundtrip gates | Stabilize the bounded BMFF writer contract for metadata items, ICC property handling, and existing OpenMeta-authored `meta` replacement | Deepen BMFF scene semantics and relation modeling where current bounded fields are too small for parity workflows |
| EXR | Keep the public target as a stable attribute-emitter contract across C++, CLI, and Python, with compare-backed gates | Keep existing-file preservation and late-bound value patching owned by the host EXR writer | Revisit only if a concrete host-neutral contract can avoid general EXR file rewriting |
| RAF / X3F | Keep RAF header-declared preview-JPEG EXIF/XMP discovery, FujiIFD/TIFF follow path, RAF header/directory geometry decode, RAFData geometry projection, standalone XMP fallback, rendered-transfer dropping of native RAF source fields, and X3F header/PROP/section-JPEG reads stable with focused compare coverage | Only add read depth that directly improves downstream transfer/export confidence | Deepen remaining RAF model-specific tables and X3F image-processing sections if parity evidence shows real user-facing gaps |
| CRW / CIFF | Keep the current bounded native CIFF projection stable and well-gated | Improve only the parts that materially affect interop or transfer workflows | Revisit deeper native legacy coverage if it becomes a recurring parity blocker |
| Photoshop IRB | Keep raw preservation stable and add compare coverage for the current interpreted subset | Expand interpreted subset only where it improves practical writer parity | Revisit broader Photoshop-resource parity after the first-class writer set is stable |
| JUMBF / C2PA | Keep bounded preserve/invalidate behavior deterministic and regression-gated | Improve public signer-handoff and bounded rewrite workflows without claiming full trust-policy parity | Revisit deeper semantics and signed rewrite coverage after the main writer contract is stable |

### Phase Ordering Summary

1. Fix public regressions and lock the sync/writeback contract.
2. Turn the current target family into a stable first-class writer set.
3. Spend follow-up effort on deeper parity lanes only after the writer
   baseline is trustworthy.

## Competitor Parity Checklist

This section is a practical tracking view for the remaining gap against
general-purpose metadata competitors.

Estimated remaining work packages:
- to reach normal still-image workflow parity close to `Exiv2`: about `8`
  major work packages
- to reach broader overall parity closer to `ExifTool`: about `12-15`
  major work packages

These are not release-percentage numbers. They are rough planning counts for
distinct parity workstreams that still matter after the current public writer
contract work.

### Package Status

Status legend:
- `Done`: public contract and regression coverage are good enough that this is
  no longer a primary parity blocker
- `Partial`: real support exists, but competitor-visible limits still remain
- `Missing`: still a clear parity gap

| Work package | Why it matters for parity | Status | Remaining package count | Main target families |
| --- | --- | --- | --- | --- |
| Public writer contract for primary targets | The bounded preserve/replace behavior is explicit and release-gated across the first-class target family | `Done` | `0` | `TIFF`, `DNG`, `PNG`, `WebP`, `JP2`, `JXL`, `HEIF/AVIF/CR3` |
| General EXIF / IPTC / XMP sync engine | Bounded five-field descriptive reconciliation and optional three-field EXIF bridge are covered by 0.8.27; broader schemas and MWG semantics remain | `Partial` | `1-2` | Cross-cutting |
| Compare-backed release validation | Repeatable release-facing read-back and compare gates cover the primary writer family and writeback modes | `Done` | `0` | Cross-cutting |
| MakerNote rewrite trust | Generic preserve/rewrite/drop trust is explicit; Nikon type 1/type 3 and Canon source-dependent layout evidence are present, but vendor-private relocation, checksum repair, and semantic guarantees still trail mature tools | `Partial` | `1` | `JPEG`, `TIFF`, `DNG`, RAW-derived lanes |
| TIFF / DNG deeper rewrite guarantees | The bounded root/ExifIFD/preview/SubIFD contract and compare-backed target modes are complete for the current scope | `Done` | `0` | `TIFF`, `DNG` |
| BMFF writer depth beyond current bounded contract | Needed for stronger `HEIF/AVIF/CR3` parity beyond the current metadata-only `meta` model | `Partial` | `1` | `HEIF`, `AVIF`, `CR3` |
| Modern container read-depth follow-through | Remaining visible read gaps are mostly here | `Partial` | `1` | `HEIF/AVIF`, `JXL` |
| Long-tail native format semantics | Matters more against `ExifTool` than against `Exiv2` | `Partial` | `2-3` | `RAF`, `X3F`, `CRW/CIFF`, `Photoshop IRB` |
| EXR target decision | EXR is a stable bounded host-emission target for the current roadmap; file rewrite remains out of scope | `Done` | `0` | `EXR` |
| JUMBF / C2PA deeper semantics | Current support is bounded and useful, but not full trust-policy parity | `Partial` | `1-2` | `JPEG`, `PNG`, `WebP`, `JXL`, `BMFF` |
| Full arbitrary metadata editing parity | Mature competitors expose a broader open-ended editor surface | `Missing` | Strategic / out of scope | Cross-cutting |

### Format-Family Gap Map

This map is intentionally coarse. It answers where the main remaining work
still sits after the current public regression and writer-contract work.

| Format family | Read parity | Transfer/write parity | Main remaining competitor gap |
| --- | --- | --- | --- |
| `JPEG` | `Strong` | `Strong` | needs continued compare-backed hardening and deeper mixed-bundle parity, not a new baseline writer |
| `TIFF` | `Strong` | `Partial` | deeper rewrite guarantees for more existing-graph and tail-preservation cases |
| `DNG` | `Strong` | `Partial` | more predictable preserve/merge behavior across target modes and raw `SubIFD` chains |
| `PNG` | `Strong` | `Partial` | stable unmanaged-chunk preservation contract and broader compare-backed validation |
| `WebP` | `Strong` | `Partial` | stable unrelated-chunk preservation contract and broader compare-backed validation |
| `JP2` | `Strong` | `Partial` | stronger managed-box preservation guarantees and more roundtrip validation |
| `JXL` | `Strong` on current lanes | `Partial` | more explicit box-preservation guarantees and deeper `brob` realtype follow-through |
| `HEIF / AVIF / CR3` | `Strong` on tracked lanes | `Partial` | BMFF writer depth and deeper scene/relation semantics beyond the bounded current model |
| `EXR` | `Bounded but real` | `Stable bounded host emission` | file-level rewrite is out of scope; late-bound patching remains host-owned |
| `RAF / X3F` | `Partial` | not a main writer lane | deeper RAF model-specific native tables and X3F image-processing sections beyond current carrier/header/property lanes |
| `CRW / CIFF` | `Partial` | bounded | legacy native depth still trails mature tools |
| `Photoshop IRB` | `Partial` | bounded preservation | interpreted subset still smaller than mature tools |
| `JUMBF / C2PA` | `Partial` | bounded | deeper semantics, trust-policy behavior, and signed rewrite parity remain out of scope |

### Practical Readout

If OpenMeta stops after the current writer-contract work, it can already argue
that it is close to competitor parity on the main tracked still-image targets.

The latest read-gap closure added RAF preview-JPEG EXIF/XMP discovery before
the native FujiIFD/raw section and kept native RAF fields in the rendered-image
safety drop set. This closes a common competitor-visible RAF read gap without
making RAF a rendered-output writer lane.

To get materially closer to `Exiv2`, the remaining work is mostly:
- finish stable writer guarantees for the first-class target family
- finish the broader sync policy
- harden compare-backed release validation
- improve TIFF/DNG/BMFF rewrite trust

To get materially closer to `ExifTool`, OpenMeta also needs:
- more long-tail native format depth
- broader general editing behavior
- deeper `JUMBF/C2PA` semantics
- broader host-side EXR attribute typing only when demanded by a concrete writer

### Execution Order

Use this as the practical delivery order for the remaining parity work.

Priority legend:
- `Now`: should be in the next active delivery slice
- `Next`: should start after the `Now` slice is stable
- `Later`: important for broader parity, but not the next blocker

| Work package | Priority | Why this order |
| --- | --- | --- |
| Public writer contract for primary targets | `Done` | The bounded contract and release gates are complete |
| General EXIF / IPTC / XMP sync engine | `Now` | This is still one of the biggest adoption blockers for general edit workflows |
| Compare-backed release validation | `Done` | Primary targets and writeback modes have release-facing compare gates |
| TIFF / DNG deeper rewrite guarantees | `Done` | The bounded target modes and graph-preservation contract are release-gated |
| BMFF writer depth beyond current bounded contract | `Now` | `HEIF/AVIF/CR3` are real targets; compact `iloc` normalization is complete and broader bounded graph depth remains |
| MakerNote rewrite trust | `In progress` | Generic behavior fails closed; Nikon type 1/type 3 and Canon source-dependent layouts are classified, while vendor-private relocation and integrity lanes remain |
| Modern container read-depth follow-through | `Next` | Visible gap, but less urgent than finishing the current writer baseline |
| EXR target decision | `Done` | EXR remains a stable bounded host-emission target; file rewrite is out of scope |
| RAW curve/data applicability model | `In progress` | Coarse descriptor-backed rendered-source filtering is now available in prepare; precise RAW interpretation still needs curve/LUT metadata tied to the actual raw data storage path before it is called active |
| Long-tail native format semantics | `Later` | Matters more for broad `ExifTool` parity than for the first still-image writer milestone |
| JUMBF / C2PA deeper semantics | `Later` | Current bounded behavior is already useful; deeper trust semantics should wait until the core writer contract is stable |
| Full arbitrary metadata editing parity | `Later` | Strategic follow-up, not part of the next parity-closing milestone |

Suggested delivery sequence:
1. Extend explicit native writeback beyond the completed date, technical,
   capture, geometry, descriptive, flat IPTC Core location, and editorial mappings.
   The 0.4.128 location batch covers five singleton fields; 0.4.129 adds
   Headline, Instructions, and Transmission Reference. Version 0.4.130 adds
   creator job title, caption writer, category, supplemental categories, and
   urgency, plus combined atomic writeback of all 20 supported text/priority
   groups. Together with the date API this covers the 24 active IPTC assignments
   in the documented ExifTool copy inventory, with explicit exclusions and no
   overall parity claim. Version 0.4.131 adds primary GPS latitude/longitude and
   altitude/reference writeback, including exact rational precision and GPS
   version companions. Additional capture fields and destination GPS remain
   separate feature batches. Version 0.4.132 adds explicit selection
   of one structured location and atomic five-field flat-XMP/IPTC reconciliation,
   with record multiplicity, conflict, dirty removal, and persistence contracts.
   Reverse construction of structured locations and geographic inference remain
   outside this bounded projection. Version 0.4.133 adds GPS UTC date/time and
   speed/track/image-direction writeback with exact fractions, explicit timezone
   normalization, reference pairs, and snapshot persistence. Receiver quality
   metadata is covered by version 0.4.135. Version 0.4.134 adds destination
   latitude/longitude, bearing/reference, and distance/unit writeback with exact
   precision, paired transactions, historical unit-label compatibility, and
   JPEG/Classic TIFF/BigTIFF persistence. Version 0.4.135 adds receiver status,
   measure mode, DOP, differential correction, and horizontal error. Version
   0.4.136 adds satellites, map datum, processing method, and area information,
   with explicit text encoding. Together the five GPS APIs cover all 32 native
   GPS IDs in the repository under bounded version/encoding/precision contracts.
   Version 0.4.137 adds twelve closed capture-setting enums and explicit
   five-field flat-XMP-to-structured-location construction. Version 0.4.138
   adds exact SubjectDistance, DigitalZoomRatio, ExposureIndex, and FlashEnergy
   writeback with explicit sentinel rules. Versions 0.5.2 and 0.5.3 add
   LensSpecification, ImageUniqueID and APEX reverse APIs. Version 0.5.4 adds
   complete focal-plane/subject groups. The 0.5.4 milestone audit identifies
   portable precision, sensitivity alias and malformed-value gaps; version 0.5.5
   closes them with exact primary capture fractions, scalar validity checks and
   managed alias reconciliation. Version 0.4.139 adds
   complete scalar/five-child Flash bitfield writeback with reserved-bit and
   whole-structure removal rules. Version 0.4.140 adds LightSource writeback
   for 32 defined codes, rejects ambiguous Daylight text, and preserves the
   code 1/25 distinction in generated portable XMP. Version 0.4.141 adds
   a complete seven-tag sensitivity group, with explicit type relationships,
   LONG companions, latitude dependencies and whole-group conflict/removal rules.
   Version 0.4.142 adds six independent camera/lens/spectral printable-ASCII
   fields in one combined batch, including canonical portable namespaces and
   shared transaction, persistence and platform checks. The capture-related
   APIs now cover 65 distinct ExifIFD targets across fifteen APIs, including camera
   text and excluding GPS. ISO and ExposureBiasValue each overlap two APIs.
   Version 0.5.6 adds exact-key typed editing, additional capture scalars and
   six environment fields. Version 0.5.7 adds six encoding/composite fields,
   including bounded binary exposure structure and byte-order conversion.
   Version 0.5.8 adds four structured capture fields.
   Existing target-image filtering retains 62 of the 65 source tags.
   Portable capture round-trip closure builds on 0.5.5; see
   `docs/capture_sync_milestone.md` for evidence, gaps and acceptance checks.
   Geographic inference and arbitrary structured-location merging remain excluded.
   See `docs/translation.md`.
2. Retain the completed writer-baseline and compare-backed release gates while
   extending validated foreign `BMFF` graph shapes.
3. Continue the Nikon inventory beyond standard embedded-TIFF offsets, then
   apply the same vendor/version-specific offset and integrity evidence pattern
   to Canon, Olympus, and Sony; enable rewrite only for fully verified lanes.
4. Follow through on modern-container read depth and long-tail native semantics.
   EXR remains a stable bounded host-emission target; file rewriting is outside
   the current contract.

### Now Slice Implementation Board

This board turns the current `Now` slice into concrete delivery checklists.

The sync item here means the bounded next-slice policy completion needed for
practical writer parity. It does not mean full arbitrary EXIF/IPTC/XMP sync
parity across every workflow.

#### 1. Public Writer Contract For Primary Targets

- [x] document final preserve-vs-replace behavior for existing embedded XMP on `TIFF`, `DNG`, `PNG`, `WebP`, `JP2`, `JXL`, and bounded `BMFF`
- [x] document final preserve-vs-replace behavior for destination sidecars across embedded-only, sidecar-only, and dual-write flows
- [x] lock explicit unmanaged-metadata preservation rules for unrelated chunks, boxes, items, and tails per target family
- [x] add compare-backed read-back gates for each first-class target instead of relying mainly on API-shape regression coverage
- [x] make CLI and Python surfaces describe the same writeback behavior and path-derivation rules as the C++ helper
- [x] reduce remaining target differences to documented limits instead of accidental implementation details

Evidence: `docs/writer_target_contract.md` defines per-target preserve/replace
rules and the remaining bounded limits. The BMFF section now makes the item-id
width rule explicit: supported foreign `iloc` version 0/1 graphs can be
upgraded to output `iloc` version 2 when inserted metadata needs 32-bit item
IDs, while unsupported graph shapes or exhausted 32-bit ID space still fail
safely.

#### 2. Bounded EXIF / IPTC / XMP Sync Layer

- [x] publish one final precedence table for source embedded XMP, destination embedded XMP, and destination sidecar XMP
- [x] lock conflict behavior for generated EXIF-to-XMP and IPTC-to-XMP projections when existing XMP is also present
- [x] lock canonical generated-XMP writeback behavior for embedded-only, sidecar-only, and dual-write flows
- [x] lock namespace preservation and canonicalization rules for managed vs unmanaged XMP content
- [x] add regression cases for mixed embedded-plus-sidecar destination states across the primary target family
- [x] document the explicit non-goals of this bounded sync layer so it is not confused with full arbitrary sync parity

Evidence: `docs/xmp_sync_policy.md` now defines the bounded public policy,
including carrier precedence, generated-vs-existing conflict behavior,
writeback modes, namespace handling, strict paired IPTC creation-date
projection, and non-goals. The release-facing transfer tests cover
source/destination carrier precedence, generated EXIF/IPTC versus existing XMP
conflicts, canonical managed namespace replacement, paired IPTC date/time
composition, JPEG/TIFF read-back, and persisted embedded/sidecar writeback
across the primary writer target family.

#### 3. Compare-Backed Release Validation

- [x] promote the current primary-target roundtrip checks into explicit release-facing compare gates
- [x] add compare-backed validation for `TIFF`, `DNG`, `PNG`, `WebP`, `JP2`, `JXL`, and bounded `BMFF` target outputs, including fail-safe rejection for unsupported foreign top-level `meta` BMFF shapes
- [x] cover embedded-only, sidecar-only, and dual-write XMP flows in release-facing compare validation
- [x] add compare-backed validation for explicit sidecar-base overrides and destination-sidecar cleanup behavior
- [x] gate the primary writer family on deterministic read-back of managed metadata after edit/apply
- [x] keep public parity claims tied to compare-backed evidence instead of only unit or smoke coverage

Evidence: this plan keeps parity language at the supported-lane level and ties
release claims to `openmeta_gate_transfer_release`, compatibility-dump
read-back, and image-usability gates. BMFF high-item-ID insertion is covered by
a release-gated API roundtrip that writes into an `iloc` v2 graph and scans the
result back as one Exif item and one XMP item.

#### 4. TIFF / DNG Deeper Rewrite Guarantees

- [x] lock rewrite guarantees for classic TIFF and BigTIFF root IFD, `ExifIFD`, preview chains, and target `SubIFD` preservation
- [x] lock explicit DNG behavior for `ExistingTarget`, `TemplateTarget`, and `MinimalFreshScaffold`
- [x] add compare-backed roundtrip gates for preview chains, raw `SubIFD` merge behavior, and `DNGVersion` persistence
- [x] document preserve-vs-replace guarantees for existing auxiliary IFD chains and downstream tails
- [x] harden read-back and rewrite tests around mixed existing metadata carriers on camera-like TIFF/DNG files
- [x] define the bounded edge of TIFF/DNG rewrite depth clearly enough that hosts know what is guaranteed and what is not

Evidence: `docs/writer_target_contract.md` defines the bounded TIFF/DNG
rewrite contract and DNG target-mode behavior. Release-facing
compatibility-dump tests now cover classic TIFF, DNG, and BigTIFF DNG-style
merge outputs with preview-tail preservation, `SubIFD` auxiliary-tail
preservation, existing root/preview/`SubIFD` XMP carrier replacement,
embedded-versus-sidecar precedence, and `DNGVersion` read-back.

#### Done-When Readout

- [x] the first-class target family has one explicit public writer contract
- [x] the bounded sync-policy layer is documented and regression-gated
- [x] release-facing compare validation covers the main still-image writer set
- [x] `TIFF/DNG` rewrite guarantees are strong enough to stop being a primary parity blocker
- [x] the next work slice can move to bounded `BMFF` depth instead of still backfilling the writer baseline

### Host Integration And Adoption Backlog

This backlog captures adoption-oriented work that supports host projects with
flat metadata models and deferred output writes. It should not replace the
writer-confidence slice above; it should be sequenced around it.

#### Near-Term Host Contract Work

- [x] publish Host Adoption Profile v1 as the narrow stable contract for
  positional snapshot read, structured diagnostics, snapshot persistence,
  FlatHost reconciliation, and the typed codec-operation schema; keep prepared
  bundle construction/execution outside the profile
- [x] add a small runtime capability query API for read, structured decode,
  transfer preparation, and target edit support by format and metadata family
- [x] mark public host-facing APIs with stability levels such as stable,
  experimental, or internal; start with `visit_metadata(...)`, snapshot
  read/build, fileless execution, and bundle execution
- [x] publish the generic `FlatHost` mapping contract: name style, duplicate
  handling, type projection, deterministic ordering, and namespace behavior
- [x] add a deterministic compatibility dump for names, values, scalar types,
  origins, and transfer/writeback decisions so downstream tests can avoid
  binary-packet baselines
- [x] document final conflict and precedence decisions for generated EXIF/XMP,
  IPTC/XMP, source embedded XMP, destination embedded XMP, and destination
  sidecar XMP

#### Medium-Term Fidelity Work

- [x] add an opt-in raw-preserving `TransferSourceSnapshot` mode that keeps
  original carrier provenance and bounded payload bytes alongside decoded
  `MetaStore` state
- [x] preserve bounded per-carrier provenance in raw snapshots: container type,
  block kind, byte range, original order, and route identity
- [x] connect decoded entries back to the raw carrier records they were derived
  from, using snapshot-local decoded entry ids
- [x] define policy choices for raw passthrough vs decoded re-emission when the
  destination container can safely accept either form
- [x] add a diagnostic raw-carrier passthrough audit that reports candidate
  carriers and primary block reasons before any raw passthrough writer path is
  enabled
- [x] add the first opt-in snapshot raw passthrough writer path for eligible
  non-C2PA JUMBF and draft unsigned C2PA invalidation carriers
- [x] provide versioned, bounded target-neutral snapshot serialization after
  settling the first raw/provenance model; preserve store identity, duplicate
  order, typed values, origins, flags, carriers, and decoded-entry links
- [x] provide transactional typed `FlatHost` import by exact source identity,
  unique exported name, or explicit `MetaKeyView`; reject ambiguous name-only
  inverse mapping
- [x] add FlatHost remove-by-identity and remove-by-unique-name operations that
  preserve stable `Dirty | Deleted` tombstones and raw-carrier entry links
- [x] document and test the deferred reconciliation sequence: deserialize
  snapshot, import changed/add/remove FlatHost records, retain untouched
  metadata, then prepare target payloads
- [x] compatibility-lock the canonical snapshot v1 bytes with exact decode and
  re-encode coverage plus atomic rejection of unknown versions
- [x] define the typed adapter operation schema as a dedicated v1 contract,
  validate every kind-specific field against a canonical rebuild, and expose
  EXR name/type/value without route parsing
- [ ] provide full prepared-bundle serialization only if a concrete host needs
  more than the existing snapshot and prepared payload/package persistence

#### Supporting Work

- [x] improve structured diagnostics with severity, stable code, carrier/family,
  offset or byte range where available, and short host-facing messages
- [ ] extend resource accounting beyond current hard limits with preflight
  estimates for prepared transfers, sidecar output, and serialized snapshots
- [x] add clean-room public micro fixtures for host integration tests; do not
  vendor large binary assets, third-party source drops, or scraped/spec text
- [ ] add examples for `read bytes -> snapshot -> target bytes -> edited bytes`
  and `visit_metadata(...) -> flat host attribute list`
- [x] add the allocation-free bounded random-access source foundation with
  exact reads, short-read/I/O/source-change results, and caller-owned request
  and byte accounting; format support still requires the scanner and decoder
  work below and must not silently materialize the complete source
- [x] keep OpenMeta C++20-only; C++17 consumers own any dedicated private
  wrapper, and no C++17 bridge is planned in this repository

#### Random-Access Read Work Packages

The host contract is a source size plus exact positional reads. It must be
implementable by file handles, network/range-backed storage, and host I/O
proxies without an OpenMeta dependency on any one host library.

1. [complete in 0.4.100] Define a borrowed
   `size + read_at(offset, destination)` source contract with
   exact-read, short-read, overflow, request-count, byte-budget, and source-size
   consistency failures. Concurrent calls against an immutable source must not
   share mutable decoder state.
2. [partial in 0.4.106] Refactor TIFF/DNG and TIFF-based camera RAW header/IFD
   traversal first. Classic TIFF, BigTIFF, DNG, RW2, and ORF structural/value
   decoding now uses caller-owned windows after type/count/range validation.
   PrintIM, GeoTIFF, Pentax DNG private data, selected self-contained
   MakerNotes, Nikon embedded TIFF/type 1, Sony outer-TIFF-relative IFDs, and
   contained Canon adjusted-base payloads are converted. Olympus outer-relative
   and modern nested IFDs, Panasonic binary tables, and Samsung STMN/Type2
   derived tables are also converted. Fujifilm self-relative and General
   Imaging Type 2 source layouts are converted. Kodak fixed-layout records and
   outer-TIFF-relative Type 8, Type 10, and Type 11 IFDs plus their vendor
   subtables are converted. Mixed-base Ricoh, Nintendo, Casio, Minolta, and FLIR
   paths are converted; Canon external derived subtables and unknown vendor
   layouts stay explicit residuals.
3. [complete in 0.4.109] Refactor shallow sequential container scanners and
   payload extraction for JPEG, PNG, WebP, GIF, and EXR, then bounded box
   traversal for BMFF, JP2, and JXL. JPEG, PNG, WebP, JP2, JXL, and ISO-BMFF
   scanning now has callback/span descriptor parity, caller-owned read windows,
   explicit source failures, and no image/media-payload reads. BMFF parity
   includes brands, item tables/references, ICC properties, and nested CR3
   metadata wrappers. GIF extension scanning, EXR header traversal, bounded
   logical-payload fetching, and reusable decoded snapshot assembly are also
   positional. Snapshot assembly aggregates source limits across phases and
   reports unconverted enrichment paths as explicit residuals.
4. [complete in 0.4.112] Refactor native RAF, X3F, and CRW paths and declared
   embedded-container recursion. Native RAF header/directories, X3F
   header/section-directory/PROP, and CRW/CIFF directory/value traversal are
   positional. RAF preview-JPEG/FujiIFD and X3F section-JPEG enrichment now
   follows declared ranges without reading JPEG entropy or RAW image payloads.
   Undeclared source-wide compatibility searches remain bounded residual work.
5. Gate each format on byte-span versus random-reader compatibility dumps,
   malformed/short-read tests, request/byte ceilings, and real-corpus parity
   before advertising that format as random-access capable. JPEG, PNG, WebP,
   GIF, JP2, JXL, ISO-BMFF, TIFF/DNG, and EXR positional decode/snapshot paths,
   malformed/I/O behavior, payload-skip checks, and cumulative request/byte
   ceilings are covered through 0.4.109; native RAF/X3F/CRW parity, denied
   image-payload ranges, malformed offsets, scratch sizing, and cumulative
   request ceilings are covered in 0.4.111. RAF preview/FujiIFD and X3F
   section-JPEG callback/span discovery parity, nonzero range offsets,
   entropy-denied reads, decode assembly, malformed ranges, and request limits
   are covered in 0.4.112. Undeclared source-wide searches and selected
   source-wide BMFF enrichment remain explicit work.

#### Raw Snapshot Emission Policy

Raw carriers are preserved for provenance, diagnostics, and opt-in bounded
passthrough decisions. Transfer preparation still defaults to decoded
re-emission from `MetaStore`.

`raw_carrier_passthrough_audit_from_snapshot(...)` is the current diagnostic
bridge between preserved carriers and emission policy. It reports
whether each preserved carrier is a passthrough candidate for a target format,
or blocked by missing payload bytes, target carrier incompatibility, active
safety filtering, content-bound C2PA, explicit profile policy, missing decoded
entry links, or unsupported carrier kind. The audit itself does not change
bundle preparation; it is a preflight tool for host UI and test coverage.

The planned policy choices are:
- `DecodedReemit`: current behavior; OpenMeta decodes entries, applies safety
  filtering, and emits freshly prepared EXIF/XMP/ICC/IPTC/JUMBF carriers.
- `RawPassthroughWhenSafe`: opt-in behavior through
  `TransferRawCarrierPassthroughMode::WhenSafe`; OpenMeta may reuse a preserved
  raw carrier only when the target accepts the same carrier family, the payload
  was preserved in the snapshot, and the active transfer safety/profile does
  not require filtering, invalidation, or target-owned image-property rewrite.
  The current writer path is intentionally narrow: non-C2PA JUMBF and
  OpenMeta draft unsigned C2PA invalidation carriers can be reused for JPEG,
  JXL, and BMFF targets, and draft unsigned C2PA invalidation carriers can be
  reused for WebP. EXIF/XMP/ICC/IPTC still use decoded re-emission.
- `HostOwnedPassthrough`: current integration escape hatch; hosts may inspect
  `TransferSourceSnapshot::raw_carriers` and implement their own passthrough
  outside OpenMeta's writer path.

Rendered-image transfer keeps using decoded re-emission plus safety filtering.
Opaque MakerNotes, content-bound C2PA, source ICC profiles, raw color
calibration, and target-owned image properties are not raw-passthrough
candidates for rendered exports.

## Postponed Work

Still out of scope for the current milestone:
- full arbitrary metadata editing parity
- full C2PA signed rewrite / trust-policy parity
- full EXIF / IPTC / XMP sync engine
- broad TIFF/DNG and BMFF rewrite parity beyond the bounded current targets
- mandatory raw-passthrough snapshots or snapshot serialization in the default
  read path
- C ABI / opaque-handle stability commitments

## Practical Summary

OpenMeta is no longer blocked by read-path quality for adoption-oriented
transfer work.

The main opportunity now is to make the current bounded transfer core easier
to use and easier to trust across the primary export targets, instead of
continuing to expand read-only surface area first.

The 0.5.8 structured capture batch adds OECF, SpatialFrequencyResponse,
CFAPattern and DeviceSettingDescription through
`translate_xmp_structured_capture_metadata` and its Python counterpart.
The 0.5.8 combined inventory was 65 distinct native tags across fifteen APIs
(62 retained by compatible-file transfer). ABI 3 and host synchronization
remain unchanged; big-endian snapshots for the four new fields need a 0.5.8
reader. See [Structured capture data](translation.md#structured-capture-data-058).

## EXIF text update (0.5.9)

The 0.5.9 text/version batch adds UserComment, both version fields and seven
EXIF 3 text tags. The new EXIF text API also supports UTF-8 owner/lens fields.
The combined capture inventory is 75 distinct ExifIFD tags across sixteen APIs;
compatible-file transfer retains 72. Version and Artist/Software companion
requirements are explicit. ABI 3, snapshot v1 layout and host synchronization
responsibilities remain unchanged. BOM-less big-endian UserComment snapshots
require a 0.5.9 reader. See the EXIF text/version translation contract for limits
and the recorded OIIO/ExifTool reader limitations.

## EXIF 3.1 development and correction update (0.5.11)

The six development/correction fields A40D–A412 now have a shared transactional
translator, native schema validation, portable XMP and type-129 serialization.
The host must provide EXIF version 0300 or 0310 for selected writeback; no
version is inferred or changed. Compatible-file and rendered-image transfer
retain these standard processing-history fields when present. OpenMeta does not
infer processing history from RAW or MakerNote data. See
[the translation contract](translation.md#exif-31-development-and-correction-data-0511).

## Grouped timestamp destination editing (0.7.0)

Prepared bundles carry bounded primary IFD0 and ExifIFD timestamp removals,
with an explicit ExifIFD merge mode for dirty timestamp edits. Accepted XMP
owners control companion absence as well as values, even when native source
keys were missing. Edit/stream/package paths preserve unselected target native
records in that mode. Fresh emit/codec consumers reject removal-bearing bundles.
Public bundle layouts remain unfrozen under development ABI label 4; rebuild
consumers against matching headers and libraries. Source snapshot v1 is unchanged.
See [migration](migration_0_7.md) for tags, conflict policies and exclusions.

## Capture and lens destination editing (0.7.1)

The bounded ExifIFD removal and merge mode also covers ExposureTime, FNumber,
ISO/sensitivity, Flash, FocalLength and lens make/model/serial. Exact dirty native
values and deletion intents select preservation of unspecified destination
entries. Snapshot v1, edit/stream/package consumption, manual-conflict checks,
EXIF opt-out and unsupported-consumer rejection stay unchanged. Full sensitivity
owns seven members; basic ISO owns its base tag only. See
[migration](migration_0_7.md) for the 22-tag allowlist, contract versions, unfrozen
ABI-4 policy and exclusions.

## APEX and capture-settings destination editing (0.7.2)

The bounded ExifIFD removal and merge mode now covers all five APEX singleton
fields and twelve closed-enum capture settings. General capture and APEX share
ExposureBias ownership; hosts disable one overlap when composing and stage the
separate transactions before publication. Deletion intent for missing keys,
clean-exact Dirty authority, omission/conflict rules and preflight budgets match
the existing bounded lifecycle. The complete allowlist grows from 22 to 39 tags;
no new bundle layout or snapshot format is needed. Capture contract 3 and
APEX/settings contracts 2 describe the changes. ABI 4 and package-minor policy
remain. See [migration](migration_0_7.md) for exact tags and exclusions.

## GPS destination editing (0.8.0)

All five GPS translators now carry absent-native deletion and exact clean Dirty
ownership into bounded GPS IFD merges. Prepared bundles add sorted GPS value-tag
removals and an opt-in merge flag; source snapshot v1 is unchanged. Native tags
1 through 31 are bounded owners, with tag 0 maintained structurally. Unselected
and unknown destination GPS fields survive; version cleanup is destination-aware.
Conflicting versions/clear/manual edits fail before output. The public layout
requires rebuilding matching consumers, with package minor 0.8 and unfrozen ABI4.
See [migration](migration_0_8.md) for the exact contract and consumer limits.


## Spatial destination lifecycle (0.8.4)

The five native spatial fields now use bounded ExifIFD merge/removal authority:
focal-plane X/Y/unit as one translator group and two independent subject arrays.
Accepted exact native values retain their wire provenance while gaining Dirty;
complete deletion carries intent for absent source keys. Omission preserves the
destination. Existing snapshot v1/vector/stream/package paths carry this state.
The allowlist extends39 to44 without a bundle-layout change. Spatial contract2,
unfrozen ABI4 and host synchronization remain. Grouped qualification covers
classic/BigTIFF endians and bounded original-backed TIFF/DNG writes; reader,
codec, SDK, general private relocation and downstream qualification remain separate.


## Rational and identity destination lifecycle (0.8.5)

The four capture rationals, LensSpecification and ImageUniqueID now share the
bounded native ExifIFD merge/removal lifecycle. Accepted clean exact native
values retain their actual components/text and provenance while gaining Dirty;
complete eligible deletion carries absent-key intent. The sorted allowlist grows
44 to 50, using existing bundles and source snapshot v1. Rational/identity
contracts advance to 2 without signature, option or layout changes. ABI 4 and
host synchronization remain. Grouped destination qualification covers exact
sentinels, lens unknowns, ID text and bounded original-backed preservation.
Reader, codec, SDK and downstream qualification remain separate.

## Additional capture and environment lifecycle (0.8.6)

The additional-capture and environment translation contracts are version 2.
The nine fields are FocalLengthIn35mmFilm, FileSource, SceneType, Temperature,
Humidity, Pressure, WaterDepth, Acceleration and CameraElevationAngle. Accepted
exact clean native values gain `Dirty` while retaining raw rational components,
unknown numerators and reserved denominator bits, one-byte UNDEFINED codes,
flags and wire provenance. Complete eligible deletion creates or reuses
`Dirty|Deleted` native intent even when the key is absent. Omitted and ineligible
sources preserve the destination; `PreserveExisting` retains an active owner
without promotion. Existing budgets include promotion, intent and duplicate
removal; failure leaves source and output unchanged.

The shared ExifIFD merge/removal allowlist grows from 50 to 59. `Dirty` selects
merge mode; the prepared EXIF payload may also include clean live source entries.
Unspecified destination entries are preserved when absent from that payload.
Existing signatures, options, prepared bundle layout, snapshot v1 and package
selection policy remain the same. Keep development ABI label 4 and rebuild
consumers against matching headers and libraries. This batch changes no reader,
pixel/RAW transfer exclusion, vendor interpretation or codec contract.
