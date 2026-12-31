Writer Target Contract
======================

JPEG and PNG transfer planning reports ``replaced_exif_carriers`` and
``replaced_xmp_carriers`` in the execution result. These count whole
destination segments or chunks. JPEG writes ordinary APP1 XMP by default.
Opt in to linked Extended XMP for a portable packet above 65,502 bytes with
``PrepareTransferRequest::jpeg_extended_xmp_max_bytes``,
``TransferProjectionOptions.jpeg_extended_xmp_max_bytes`` in Python, or
``metatransfer --jpeg-extended-xmp-max-bytes N``. The cap applies to the
complete packet and cannot exceed 67,108,864 bytes. A sidecar retains the
unsplit XML. Reading checks the link, chunk ranges, full identifier and XML
before exposing extension fields. The MD5 identifier is for interoperability,
not authenticity. General TIFF transfers can append metadata even on a
repeated request. For byte-identical repeat edits of
the primary camera position, see :doc:`gps_editing`.

Preparation omits embedded image payloads such as Panasonic JpgFromRaw,
JpgFromRaw2, thumbnail bytes and original RAW file data. JPEG limits the
EXIF TIFF stream to 65,527 bytes. Other native containers allow up to
64 MiB for this stream, subject to read and target limits.

If serialization of a requested EXIF, XMP, IPTC or ICC block fails, check
the preparation status and code. OpenMeta returns an error and clears the
bundle, even if another block succeeded. An intentional filter, an absent
source or a field with no supported mapping can still leave a carrier
empty. Use ``TransferLossPolicy::Preserve`` when at least one selected
route must retain each value. Use ``TransferLossPolicy::Strict`` when
every selected route must do so. Both allow explicit filters and retain
per-route diagnostics.

The ExifIFD removal list has 88 tags, including RelatedSoundFile,
LightSource, MakerNote and BodySerialNumber. Mark an entry dirty and
deleted to request removal. A live entry for that tag takes precedence.
ColorSpace is separately eligible for destination
ExifIFD preservation, but is excluded from removal permission. Source
ColorSpace is filtered; an explicit host target ColorSpace specification
supplies replacement authority. Destination ExifVersion, Interop, ICC and other
unselected values remain preserved without implying agreement among them.
ImageDescription, Artist and scalar Copyright use the existing explicit IFD0
removal path. Omission remains distinct from deletion.

This page defines the bounded preserve/replace contract for OpenMeta transfer
writers.

It is scoped to metadata transfer and metadata-only target edits. OpenMeta
does not claim full arbitrary metadata-editor parity, pixel transcoding, or
byte-for-byte preservation of rewritten metadata structures.

For generated XMP merge, precedence, sidecar output, and sidecar cleanup
rules, see :doc:`xmp_sync_policy`.

The 0.8.11 native lifecycle adds selective TIFF/BigTIFF/DNG merge and removal
for DevelopmentType, DevelopmentTypeDescription, DistortionCorrection,
ChromaticAberrationCorrection, ShadingCorrection, NoiseReduction and
LearningOptOutIn. The seven fields retain processing history or learning intent
in both safety modes. Dirty native intent is explicit; omitted fields retain
destination values. Version policy remains host supplied, with no inferred
ExifVersion upgrade or complete-file profile conformance claim.
LearningOptOutIn numeric words follow target TIFF byte order. Canonical encoding
validates them before copying; other UNDEFINED fields keep their existing behavior.

Common Rules
------------

Managed metadata families are replaced only when OpenMeta has a prepared block
for that family or an explicit strip policy targets that family.

Unmanaged data is preserved as source ranges where the target edit path can
parse the container safely. If parsing finds a structure outside the bounded
contract, the edit fails with an unsupported or malformed result instead of
guessing.

Managed XMP writeback has three modes:

- ``EmbeddedOnly``: generated XMP remains in the managed embedded carrier.
- ``SidecarOnly``: generated embedded XMP blocks are suppressed and returned
  as sidecar output.
- ``EmbeddedAndSidecar``: generated XMP is written to both the embedded
  carrier and sidecar output.

Destination embedded-XMP stripping is supported only for sidecar-only
writeback on JPEG, TIFF/DNG, PNG, WebP, JP2, JXL, and bounded BMFF targets.
Destination sidecar cleanup is supported only for embedded writeback.

Image-dependent metadata is target-owned. When source and target images may
differ in dimensions, channel count, sample type, compression, orientation,
colorspace, or strip/tile storage layout, host code must preserve or provide
target-correct image buffer specs from the actual output image. Use
``PrepareTransferRequest::target_image_spec`` when the host knows target
dimensions, orientation, samples-per-pixel, bit depth, sample format,
photometric interpretation, planar configuration, compression, or EXIF color
space. OpenMeta filters source EXIF/XMP image-layout fields during prepared
transfer rather than copying stale source width/height, channel/layout,
color-space aliases, or source-local storage offsets into another file. ICC
transfer should be enabled only when the host knows that the source profile is
valid for the target pixel buffer; otherwise the host writer should keep or
inject the target profile. The Python binding exposes the same structure as
``openmeta.TransferTargetImageSpec``; the C++ and Python ``metatransfer``
command wrappers expose matching ``--target-*`` flags for smoke tests and
file-helper integration checks.

Portable XMP derives primary raster assertions from the primary TIFF and
ExifIFD entries. Auxiliary raster properties retain their own IFD scope
and cannot supply primary aliases. Rendered transfers omit native source
page and SubIFD directories. The bounded native page and SubIFD operations
remain available for compatible TIFF edits.

For existing JPEG, TIFF, PNG, WebP, boxed JP2, and boxed JPH destinations,
file and snapshot transfers check supplied raster facts before exposing edit,
emit, or sidecar output. JPEG checks stored dimensions, component count,
sample precision, and unsigned sample type. TIFF uses the primary IFD in
classic TIFF or BigTIFF to check dimensions, sample count, sample precision
and format, compression, photometric interpretation, and planar organization.
PNG uses IHDR dimensions, depth, and stored unsigned samples. Indexed PNG
has one sample per pixel. Transparency from ``tRNS`` does not add a stored sample.
WebP checks the frame dimensions against the extended canvas when present.
VP8 has three unsigned 8-bit samples plus one when it carries an alpha plane.
VP8L stores four unsigned 8-bit samples even when fully opaque. Animated PNG
and WebP and TIFF-only layout claims on PNG or WebP are outside this raster
validation profile.

For a boxed JP2 or JPH, OpenMeta checks the image header and any per-component
precision table against the codestream size marker. Dimensions use the stored
reference grid minus its origin. Component precision and integer signedness
must agree across the two headers. TIFF-specific compression, photometric,
and planar layout requests are outside the boxed raster profile. A target
with a palette or component mapping supports dimension checks. Per-component
claims on those targets and edits with raster claims on multiple codestreams
return Unsupported. The scan stops at the first tile header and checks the
Part 15 capability marker for boxed JPH. Full decoding and color-profile
conformance require separate checks.

For a selected ICC, the boxed writer uses the color specification box and
omits the primary TIFF ICC tag from the embedded EXIF it generates. It can
preserve the original TIFF profile bytes, including shared tag payloads,
when a single clean IFD0 profile passes structural checks and all selected
typed ICC fields agree. Edited profiles use the typed writer.

Orientation and output color remain explicit host metadata decisions. The
CLI uses the same check before preparation. Hosts that apply prepared bundles
directly can call ``validate_transfer_target_image_spec_for_edit(...)`` with
the original request and the destination bytes before invoking a writer.

When a host edits portable XMP orientation or dimensions before direct native
writing, ``translate_xmp_image_geometry(...)`` can project those values into
canonical TIFF/EXIF tags. It still requires the same target image spec and
fails if XMP disagrees with the actual output raster. Width and height are
stored-raster dimensions, not display-oriented dimensions after applying the
orientation transform.

For coarse transfer safety, use ``TransferProfile::safety``. The default
``CompatibleFile`` mode is for metadata repackage or recompression into a
compatible target and preserves source camera/color metadata after the
target-owned image-layout filter above. ``RenderedImage`` is for exports whose
pixels may have changed, including RAW-to-rendered outputs. It keeps general
descriptive metadata, time fields, GPS, IPTC, and portable XMP, but filters
source raw color calibration, profile/gain tables, raw digests/storage
identifiers, raw value curves, linearity limits, calibration curves,
curve-control points, linearization/crop/correction tags, vendor RAW
geometry/color/correction/private tags for Phase One/Leaf, Sony, Canon, Nikon,
Fujifilm, Pentax, Panasonic, Olympus, Kodak, Minolta, Sigma, Samsung, Ricoh,
Apple/Google computational capture fields, DJI/FLIR thermal processing fields,
Casio/Sanyo preview or face-geometry fields, KyoceraRaw WB fields, Reconyx
trail-camera processing/environment fields, HP/JVC/GE private placeholders,
Motorola source-rendering/sensor fields, Nintendo parallax/camera-info fields,
Microsoft stitch/panorama geometry fields, camera raw settings XMP, source ICC
profiles, MakerNotes, and non-C2PA JUMBF data. Host code should provide
target-correct ICC/profile data and image specs separately.

.. _transfer-safety-matrix:

Transfer Safety Matrix
----------------------

The table below is the public coarse policy for automatic transfer. It is not
a privacy policy and it is not a replacement for application-specific metadata
controls. Hosts may still strip more metadata. For per-candidate preflight UI,
``metadata_concepts.h`` exposes transfer hints such as ``safe``,
``source_bound``, ``rendered_unsafe``, and ``requires_target_image_spec``;
``transfer_concept_diagnostics_from_store(...)`` maps those hints to
keep/drop/requires-target-image-spec actions, severity tokens, and default
message text for a selected transfer mode. Descriptor-aware overloads accept
``MetadataRawDataDescriptor`` so RAW-processing diagnostics can account for a
known stored-RAW or rendered source context. Candidates and diagnostics also
report independent ``sensitivity``; ``safe`` means technically portable, not
safe to publish. Apply host consent/privacy policy to personal-contact,
person-identity, location, and legal-rights metadata.

When the host or decoder already knows that the source pixel buffer is rendered
rather than stored RAW samples, set
``PrepareTransferRequest::has_source_raw_data_descriptor`` and pass
``source_raw_data_descriptor.encoding = MetadataRawDataEncoding::Rendered``.
Preparation then filters RAW-processing metadata even under
``CompatibleFile``; this prevents RAW calibration, curve, and camera-raw recipe
data from being carried into metadata that no longer applies to the stored
pixels.

When a decoder knows that a curve/LUT-like metadata entry only applies to
compressed RAW storage, set
``source_raw_data_descriptor.requires_compressed_raw_encoding = true``. Concept
diagnostics can then drop that curve for uncompressed or packed raw buffers
while still keeping non-curve RAW facts such as black level and raw-storage
layout applicable.

When a decoder knows that a curve/LUT-like metadata entry only applies to the
primary raw plane, set
``source_raw_data_descriptor.requires_primary_raw_plane = true`` and provide
``has_plane_index`` / ``plane_index`` for the raw buffer being checked. Concept
diagnostics then drop that curve for non-primary planes and keep it conditional
when the active plane is unknown.

As of 0.5.13, preparation applies these compression and plane restrictions to
recognized curve/linearity entries when ``has_source_raw_data_descriptor`` is
true. Direct and snapshot preparation share this filter. Unknown context keeps
conditional entries, and the prepared policy decision reports the actual
removed-entry count with ``RawDataDescriptorFiltered`` (or ``SafetyModeFiltered``
when rendered-image safety takes precedence). This does not infer a decoder
stage or validate the host's descriptor against a codestream.

.. list-table::
   :header-rows: 1
   :widths: 18 28 18 18 18

   * - Metadata group
     - Examples
     - ``CompatibleFile``
     - ``RenderedImage``
     - Notes
   * - General descriptive metadata
     - title, description, creator, artist, copyright, rating, label, keywords
     - Keep
     - Keep
     - Safe because it describes the asset or authorship rather than the source
       pixel encoding.
   * - Capture time
     - ``DateTimeOriginal``, ``CreateDate``, subsecond fields, timezone offset
       fields, GPS time
     - Keep
     - Keep
     - If the output represents a new capture or synthetic composition, host
       policy should replace or strip these values.
   * - Camera and lens acquisition facts
     - ``Make``, ``Model``, ``LensModel``, exposure time, f-number, ISO, focal
       length, flash, metering mode
     - Keep
     - Keep
     - These are safe as capture facts. They are not treated as processing
       instructions.
   * - Location and IPTC editorial fields
     - EXIF GPS, XMP GPS aliases, IPTC location, caption, byline, credit,
       rights, job/reference fields
     - Keep
     - Keep
     - Privacy-sensitive data is intentionally left to host policy.
   * - Portable XMP
     - Dublin Core, XMP Rights, IPTC Extension, generated EXIF/IPTC projections
     - Keep after image-layout filtering
     - Keep after image-layout and rendered-safety filtering
     - XMP properties from raw-processing namespaces are handled separately
       below.
   * - Target image layout and storage
     - width, height, orientation, samples per pixel, bits per sample, sample
       format, photometric interpretation, compression, rows/strips/tiles,
       offsets, byte counts, thumbnail/interchange offsets
     - Target-owned; source values filtered
     - Target-owned; source values filtered
     - Host code must preserve target values or provide
       ``target_image_spec``.
   * - Output color/profile metadata
     - ICC profile blocks, EXIF/XMP ``ColorSpace``, color-space aliases,
       Photoshop ICC profile name
     - Keep only when the source profile is valid for the target pixel buffer
     - Drop source ICC/profile facts; host writes target profile
     - Rendered exports often need a new output profile such as sRGB, Display
       P3, or a host-managed working/output profile.
   * - RAW/DNG sensor and color pipeline
     - CFA pattern, black/white levels, linearization tables, linear response
       limits, RAW value curves, RAW curve control points, RAW calibration
       curves, ``ColorMatrix*``, ``ForwardMatrix*``, ``CameraCalibration*``,
       ``AsShotNeutral``, DNG private/profile tags, DNG XMP profile properties
       (``dng:*``), profile/gain tables, raw digests/storage identifiers,
       opcode/correction lists, Phase One/Leaf ``ColorMatrix1``,
       ``ColorMatrix2``, ``WB_RGBLevels``,
       sensor-calibration flat fields and linearization coefficients,
       Sony/Canon/Nikon/Fujifilm/Pentax/Panasonic/Olympus/Kodak/Minolta/
       Sigma/Samsung/Ricoh/Apple/Casio/Sanyo/KyoceraRaw/Reconyx/Motorola
       MakerNote color, HDR, source-rendering, and white-balance coefficient
       tables
     - Keep only for compatible RAW/DNG-style transfer; drop when the supplied
       source RAW data descriptor says pixels are rendered or the checked raw
       plane cannot use the metadata
     - Drop
     - These values describe how to turn original sensor data into rendered
       color. Reusing them on already-rendered pixels can make CMS or editors
       apply the raw transform twice. Curve/LUT metadata is also conditional:
       prepare can consume coarse rendered-vs-stored, compressed-only, and
       primary-plane-only descriptor hints now, while exact activity for a raw
       blob/compression mode still needs deeper descriptor binding.
   * - RAW crop, geometry, storage, correction, and private data
     - ``ActiveArea``, ``DefaultCrop*``, masked areas, opcode lists,
       distortion/vignetting/camera-profile correction data, Phase One/Leaf
       ``SensorWidth``, ``SensorHeight``, ``SensorLeftMargin``,
       ``SensorTopMargin``, ``ImageWidth``, ``ImageHeight``,
       ``CameraOrientation``, ``RawFormat``, ``RawData``, ``StripOffsets``,
       ``BlackLevel``, ``BlackLevelData``, ``SplitColumn``,
       sensor-temperature correction fields,
       Sony/Canon/Nikon/Fujifilm/Pentax/Panasonic/Olympus/Kodak/Minolta/
       Sigma/Samsung/Ricoh decoded RAW geometry/storage/lens-correction fields
       such as SR2/SRF, RAF header/directory/RAFData fields, MinoltaRaw
       PRD/RIF/WBG tables, Pentax lens-correction tables, Panasonic sensor
       subtables, Olympus
       image-processing/raw-development tables, Kodak sensor/black-level/
       raw-histogram fields, Samsung Type2 raw/color/correction fields, Ricoh
       sensor/crop/vignetting fields, Apple computational capture/HDR fields,
       Google HDR+ and shot-log fields, pixel-shift, multi-shot, composite,
       and auto-lighting optimizer fields, DJI thermal parameter tables, FLIR
       thermal raw-data/radiometric calibration/palette/PiP fields,
       Casio/Sanyo preview image, face geometry, and private data-dump fields,
       Reconyx trail-camera environment/trigger fields, HP/JVC/GE private
       placeholders, Motorola sensor fields, Nintendo parallax/camera-info
       fields, Microsoft stitch/panorama geometry fields, Canon
       crop/aspect/color-data tables, and Nikon NEF/distortion/vignette tables
       or named correction fields
     - Keep only for compatible RAW/DNG-style transfer; drop when the supplied
       source RAW data descriptor says pixels are rendered
     - Drop
     - These values are tied to the original sensor geometry and raw-processing
       pipeline. Vendor-private RAW/source tables are dropped in rendered mode
       even when individual fields are unknown, while named entries also
       receive narrower color/WB/geometry/correction buckets. Use
       ``phaseone_raw_geometry_from_store()``,
       ``phaseone_raw_processing_from_store()``, and
       ``vendor_raw_processing_from_store()`` only to interpret source RAW
       metadata; rendered exports need target-owned geometry and color/profile
       data.
   * - Camera raw settings XMP
     - ``crs:*`` development settings and raw-edit recipe metadata
     - Keep; drop when the supplied source RAW data descriptor says pixels are
       rendered
     - Drop
     - A rendered file should not normally carry a source raw-edit recipe
       unless the host intentionally writes a sidecar/workflow record.
   * - Opaque MakerNote payloads
     - vendor MakerNote blobs and private nested IFDs
     - ``Keep`` carries the original raw ``ExifIFD:MakerNote`` payload as
       unverified opaque bytes; ``Drop`` omits it; unavailable ``Invalidate``
       and ``Rewrite`` fail closed to ``Drop``
     - Drop
     - Decoded safe facts can still be carried through standard EXIF/XMP
       fields; decoded-only vendor sub-IFDs are not reconstructed. Opaque
       preservation does not relocate nested vendor offsets, repair checksums,
       or prove semantic readability after EXIF repacking. Use
       ``makernote_transfer_audit_from_store(...)`` for generic trust and
       ``makernote_layout_transfer_audit_from_store(...)`` for bounded layout
       evidence. The layout audit identifies Nikon type 1 notes as
       outer-TIFF-dependent, can validate standard embedded-TIFF offsets in
       canonical Nikon type 3 notes, and conservatively identifies plausible
       Canon source-dependent IFD notes when the EXIF camera make is Canon.
       Canon recognition explicitly reports an ambiguous source offset basis
       and does not make the note rewritable. The audit does not validate
       vendor-private binary offsets or checksums.
       Preserving an existing destination MakerNote during an unrelated target
       edit is safer than transferring a source note into a new EXIF layout
       because the destination's established offset relationships can remain
       intact.
   * - C2PA and JUMBF
     - APP11/JUMBF boxes, C2PA manifests, assertions, signatures
     - Follow explicit JUMBF/C2PA policy
     - Drop non-C2PA JUMBF; invalidate C2PA by default if it would otherwise
       be kept
     - Pixel-changing exports need a new content binding and signature from
       the host or signer.
   * - Embedded previews and thumbnails
     - TIFF preview pages, SubIFD previews, JPEG interchange thumbnail data
     - Preserve only within bounded target-owned rewrite rules
     - Target-owned; host should regenerate or preserve target previews
     - Source previews commonly describe the source pixels, not the rendered
       target.

Target Summary
--------------

.. list-table::
   :header-rows: 1
   :widths: 14 28 38 20

   * - Target
     - Managed embedded carriers
     - Preserve/replace rule
     - Main limits
   * - ``JPEG``
     - APP1 EXIF, APP1 XMP, APP2 ICC, APP13 IPTC/IRB, bounded APP11
       JUMBF/C2PA
     - Replace matching recognized leading metadata segments; preserve
       unknown leading segments and image scan data.
     - Not a general JPEG marker editor.
   * - ``TIFF``
     - root TIFF tags, EXIF/GPS/Interop IFDs, bounded page/SubIFD chains, XMP
       tag 700, IPTC 33723, ICC 34675
     - Rewrite bounded IFD structures and append new metadata tail data;
       preserve unrelated root tags and bounded downstream tails.
     - Not arbitrary nested-IFD graph rewrite.
   * - ``DNG``
     - same as TIFF plus DNG target-mode policy and minimal ``DNGVersion``
       synthesis
     - Uses the TIFF-family rewrite contract; preserves DNG core target tags
       when merging non-DNG source metadata into an existing DNG target.
     - Not a full DNG-specific rewrite engine.
   * - ``PNG``
     - ``eXIf``, XMP ``iTXt``, ``iCCP``
     - Insert prepared chunks after ``IHDR``; replace matching managed chunks;
       preserve unrelated chunks.
     - Requires valid PNG with terminal ``IEND``.
   * - ``WebP``
     - ``EXIF``, XMP RIFF chunk, ``ICCP``, bounded ``C2PA``
     - Replace matching managed RIFF chunks; preserve unrelated chunks; patch
       ``VP8X`` feature bits.
     - EXIF/XMP/ICC edits require an existing ``VP8X`` chunk.
   * - ``JP2``
     - EXIF and XMP UUIDs for file edits, ``jp2h/colr`` ICC
     - Replace matching top-level metadata boxes; rewrite ``jp2h`` only to
       replace/insert ``colr``; preserve unrelated boxes and unrelated
       ``jp2h`` children.
     - Does not synthesize ``jp2h``; requires one existing ``jp2h`` for ICC.
   * - ``JXL``
     - top-level ``Exif``, XMP ``xml`` box, ``jumb``, ``c2pa``
     - Replace matching top-level boxes; preserve signature and non-managed
       boxes; classify ``jumb`` as generic JUMBF or C2PA.
     - ICC is encoder handoff only; file edit emits uncompressed prepared
       metadata boxes.
   * - ``HEIF`` / ``AVIF`` / ``CR3``
     - BMFF metadata items (``Exif``, XMP ``mime``, JUMBF/C2PA), bounded
       ``colr/prof`` ICC properties, plus OpenMeta-authored metadata-only
       ``meta`` boxes
     - Preserve camera EXIF and patch reserved CR3 XMP. Update item graphs,
       movie offsets and primary ICC properties for supported HEIF and AVIF
       layouts.
     - Does not rewrite arbitrary BMFF scene/property graphs.
   * - ``PSD``
     - EXIF, XMP, IPTC IIM and ICC image resources
     - Preserve unselected resources and all bytes after the resource section.
     - Existing PSD v1 only. Bitmap and indexed modes reject ICC replacement.
   * - ``EXR``
     - flat text or typed per-part metadata through the EXR emitter or
       adapter batch
     - No file rewrite contract today; host applies prepared attributes
       through its own EXR writer.
     - Attribute-emitter target, not a file edit path.

When any decoded IPTC dataset is dirty, JPEG APP13 and TIFF tag 33723 payloads
are rebuilt from the active decoded datasets. A preserved raw Photoshop IPTC
resource is used only while those datasets remain untouched, so translated or
edited native IPTC cannot be shadowed by stale raw bytes.

JPEG
----

The JPEG editor replaces all copies of a selected carrier in the primary
image. It checks markers after image tables and between scans. In-place
replacement requires matching leading segments of the same size and no
other changes. A rewrite preserves the image data and unrelated markers.
It updates valid MPF references and removes obsolete C2PA fragments.

OpenMeta groups APP11 fragments by instance number and repeated box header.
Only ``jumb`` and ``c2pa`` boxes enter this path. JPEG XT residual and HDR
layers belong to the destination image and remain in place. Transferring
a JPEG XT source does not copy its layers into a different image.

With ``Keep``, the JPEG writer uses the source TIFF byte order and reserves
an unchanged MakerNote's position when the decoder recorded its offset.
Conflicting reservations or an oversized APP1 stop preparation. The
writer can preserve supported private values outside the note. It warns
when a decoded private record points to an earlier TIFF value it cannot
place. Copying the earlier bytes could restore a field the host removed.
From 0.8.49, the writer can also reserve independently owned Olympus
camera identifiers, retain a shared Epson comment once and rebuild a
four-row Kodak ``0x8290`` directory. It refuses layouts that would expose
new data at a recognized unreadable reference in an older Olympus or
Epson note. See :doc:`transfer_editing` for the required read options.
New stores and version 1 snapshots can lack position information. Check
the vendor fields your application needs after rewriting.

When preparing EXIF, OpenMeta reports an IFD0 ``0xA005`` pointer as
unmapped. It cannot establish the intended owner from the offset alone.
One camera layout has a single misplaced LONG pointer, no ExifIFD link
and a single decoded interoperability directory with a binary
InteroperabilityIndex (``0x0001``). The standard index requires ASCII.
In that layout the writer reports the unchanged UNDEFINED index as
invalid and skips it. Other serializable fields keep their own results.
The reader still exposes the original fields. Use ``Preserve`` to refuse
the write when the selected outputs would lose them.

Deleting the last native EXIF, XMP, IPTC or ICC entry requests removal of the
enabled carrier. Without a privacy filter, an absent source alone leaves
destination metadata in place.

On JPEG, PNG and WebP, a privacy edit retains a known destination EXIF
orientation from 2 through 8 even when the filter removes the last camera
field. File edits can read the destination orientation. Set it explicitly
in ``target_image_spec`` for a standalone bundle or to override the target.

Inspect application trailers separately. For example, a Samsung JPEG can
retain a mobile country code (``MCCData``) after the end marker even when
``omit_gps`` is enabled.

If the donor never contained a carrier, a JPEG privacy edit requires a
replacement or an explicit removal for that enabled destination carrier.
Both ``omit_gps`` and ``omit_personal`` apply to EXIF and XMP. Personal
filtering also applies to IPTC resource 0x0404. Without a decision the
edit returns ``Unsupported`` before writing. Supply a replacement or set
the corresponding ``remove_existing_*`` flag and replan. Explicit XMP
stripping also satisfies the XMP requirement.

For file and snapshot preparation, use ``jpeg_remove_missing_exif``,
``jpeg_remove_missing_xmp`` or ``jpeg_remove_missing_iptc`` to authorize
removal of a specific enabled carrier if it has no replacement. The CLI
accepts ``--jpeg-remove-missing`` followed by ``exif``, ``xmp`` or ``iptc``.
Repeat this option to authorize another carrier. Serialization errors
still stop the operation.

Disabled carriers, free text and arbitrary private fields require
separate review.

With EXIF enabled the writer also clears the selected GPS or serial
fields in recognized FLIR APP1 records. Unsupported checksums or
incomplete records can prevent the edit. Check the status before
publishing any file.

PNG and WebP
------------

With ``omit_gps`` or ``omit_personal``, each enabled EXIF or XMP
carrier on the destination requires a replacement or a removal. Deleting
or filtering the last selected field requests removal unless a replacement
is needed to preserve the destination orientation. If the donor
never contained a matching carrier, the writer returns ``Unsupported``
before writing. This also applies to package replay. A disabled carrier
stays in place.

Set ``remove_missing_exif`` or ``remove_missing_xmp`` on the C++ request
or Python projection options to discard an enabled carrier when no
replacement is available. Both CLIs accept ``--remove-missing exif`` and
``--remove-missing xmp``. These options also work on JPEG. They require
an active privacy filter and never override a serialization failure.

A change removes existing ``caBX`` or ``C2PA`` chunks. A no-op preserves
the original bytes, including credentials. Arrange signing separately.

The PNG editor checks the input color space of a new ICC profile against
``IHDR``. Color types 0 and 4 require GRAY. Types 2, 3 and 6 require
RGB. Writing ``iCCP`` removes ``sRGB``. Other edits preserve ``sRGB``.
This check covers the profile header. It does not convert pixels.

For PNG ``tEXt``, ``zTXt`` and ``iTXt``, personal filtering removes
``Author``, ``Artist`` and ``Copyright``. With EXIF enabled, the writer
also removes selected ``exif:`` GPS or personal keywords. It drops opaque
ImageMagick raw EXIF, APP1 and XMP profile copies for enabled carriers.
With IPTC enabled, personal filtering drops raw IPTC and 8BIM copies.
Check other text and private metadata separately.

WebP metadata output requires an existing ``VP8X`` chunk. The editor
updates the EXIF, XMP and ICC flags. The RIFF length must cover the file.

TIFF And DNG
------------

TIFF-family editing supports classic TIFF and BigTIFF.

An empty source preserves the validated target unless the request
selects a destination change such as privacy filtering. A manually constructed bundle without a TIFF update still
requires ``PlanTiffEditOptions::require_updates = false``. A merge flag alone
does not request a tag change.

Reapplying an identical edit to OpenMeta output preserves the source bytes
when the selected directories, tag types, counts and payloads already match
the final merge. The plan keeps its requested tag counts. Apply emits zero
updates and the package uses one source range. Removing an absent field
also avoids growth when the final directories match. A real change can
append new directories and values. This operation does not compact a file
or guarantee erasure of previous metadata.

The planner validates the bounded layout and inspected directories. Pixel
decoding and full TIFF or camera RAW conformance checks remain with the host.
Keep the bundle and input unchanged between planning and application.
See :doc:`transfer_editing`.

Managed updates include:

- root IFD metadata tags such as XMP tag 700, IPTC tag 33723, and ICC tag
  34675
- EXIF payload materialized as bounded TIFF-family IFD structures
- EXIF/GPS/Interop pointer regeneration
- retention of the destination page chain and auxiliary images in TIFF
  and BigTIFF
- preserving an existing target ``InteropIFD`` when a replaced ``ExifIFD``
  omits its own interop child

For a plain ``Tiff`` destination, both safety modes select primary descriptive
and camera metadata such as Make, Model, resolution, timestamps, Artist,
Copyright and ratings. EXIF, GPS, IPTC, ICC and XMP follow their own carrier
policies. The writer keeps the destination's pixel layout, color map, JPEG
tables, strip and tile storage, GeoTIFF fields, Photoshop image data and
unknown private root fields. A DNG donor cannot turn an ordinary TIFF into a
DNG by supplying ``DNGVersion`` or RAW calibration tags. Supply any explicit
output raster facts through ``target_image_spec``.

A replacement camera record in plain TIFF clears the previous ExifIFD
and GPS directory when the donor omits them. Camera identification,
capture timestamps and non-layout EXIF or GPS values indicate a replacement.
Software, Artist, XMP and target layout updates alone preserve the camera
record. Use the destination merge flags for partial updates. Removing
the final ExifIFD field also removes its pointer.

With EXIF enabled, ``omit_gps`` and ``omit_personal`` also apply to the
destination, even with an empty donor. The prepared flags
``redact_tiff_gps`` and ``redact_tiff_personal`` select the GPS directory
and recognized author, rights, owner and serial fields respectively.
Either flag removes opaque MakerNotes and DNGPrivateData. For plain TIFF
and BigTIFF, these filters cover the primary IFD, inspected pages and
immediate SubIFDs, including their linked ExifIFDs. Shared ExifIFDs
remain shared. A parent loses its link if filtering empties the directory.

A TIFF edit can redirect the active directories and leave the old bytes
in the file. For physical removal, write a clean file and check it before
publication. Inspect deeper directories, retained packets and free text
separately.

Writing or removing primary IPTC also removes old IPTC resource 0x0404
from the destination Photoshop tag. Unrelated resources keep their bytes.
A malformed resource sequence prevents the edit. For separately packed
EXIF, the plain TIFF editor skips individual malformed structured capture
values and reports the count in the plan message and emission result.
ColorMap and JPEGTables do not supply portable XMP metadata.

A donor thumbnail or RAW SubIFD has no implied correspondence to a TIFF
page. Preparation omits donor pages and SubIFDs. The edit path also ignores
them in a separately serialized EXIF block. The standalone EXIF serializer
can still write its own directories. The TIFF intermediate payload has a
64 MiB ceiling. JPEG APP1 framing limits still apply to JPEG output.

A primary XMP replacement removes references to the same old packet from
the inspected pages and immediate SubIFDs. A different packet at another
offset remains independent, even if its contents match. An explicit
``strip_existing_xmp`` operation can remove independent packets too. A
directory edited for XMP can move while its image storage stays in place.

Source IFD offsets are never copied as ordinary metadata values when OpenMeta
does not also materialize their child directory. This currently applies to
``GlobalParametersIFD`` (``0x0190``) and DNG ``ExtraCameraProfiles``
(``0xC6F5``): prepare omits the source pointer and reports it as an unsupported
EXIF entry. An existing target pointer and its target-owned child bytes remain
unchanged during TIFF/DNG rewrite. Fresh output therefore contains neither a
dangling source offset nor a partially reconstructed auxiliary directory.

The same target-owned rule is applied before packaging EXIF/XMP metadata for
JPEG, PNG, WebP, JP2, JXL, BMFF-family targets, and EXR text attributes.
Source descriptive tags such as make/model/date/GPS/copyright continue to
transfer; source image-buffer facts do not become target image facts unless a
host supplies target-correct values through ``target_image_spec`` or another
writer-specific path.

Unrelated root IFD tags are preserved. Rewritten structures may be repacked
into new offsets appended to the file; offset identity is not part of the
contract.

TIFF and backing DNG edits exclude the donor InteropIFD and related
image fields. An existing destination InteropIFD can be retained on
a camera update. Deleting the entire ExifIFD removes its children too.

DNG uses the TIFF-family rewrite contract. Existing and template targets
require a backing container. Select the existing-target or template-target
mode for a compatible RAW metadata transfer. When the target has CFA or
LinearRaw storage, the target owns the RAW and preview IFDs, native camera identity and
MakerNote, and the RAW calibration, profile and digest fields. OpenMeta
keeps the backing pixel data and directory relationships while applying
portable metadata. Native lens make and model retain their original values
or absence. A portable XMP lens value can differ from native EXIF. The
compatible profile retains the existing explicit ICC carrier controls.

When a host supplies native raster facts, OpenMeta locates a unique primary
RAW IFD through the main TIFF chain and SubIFDs. The IFD must agree with the
supplied facts before file, CLI or snapshot edits publish output. Multiple
primary RAW IFDs and a RAW tree with no primary IFD are unsupported for
raster validation. The metadata-only edit can preserve the backing RAW
graph without identifying a unique primary.

For ``metatransfer --target-dng``, both command-line tools default to
``existing_target``. Select ``minimal_fresh_scaffold`` explicitly to create a
DNG declaration. Existing and template edits on an ordinary TIFF without
a root DNGVersion use TIFF edit rules and cannot introduce that tag.
The library preparation default remains ``MinimalFreshScaffold``.

When the edit supplies backing bytes, portable XMP can include camera
and lens fields that match the native primary directories. OpenMeta
compares each clean field, including lens specification and serials,
with its destination value. Privacy filters still take precedence.
Target-free preparation has no such evidence and omits these clean
donor fields. Host-authored edits keep their explicit projection rules.
Use ``prepare_metadata_for_existing_target_file`` or the file and snapshot
execution helpers to provide the destination.

The minimal fresh scaffold supplies DNGVersion 1.6.0.0 when required.
Existing and template scaffolds preserve their version unless an eligible
dirty version is supplied in CompatibleFile mode. A physical RAW DNG keeps
its own version. Existing/template removal-only preparation can use the
target's core metadata.

PNG
---

The PNG edit path requires a valid PNG signature, an ``IHDR`` chunk, and a
terminal ``IEND`` chunk.

Prepared ``eXIf``, XMP ``iTXt``, and ``iCCP`` chunks are inserted immediately
after ``IHDR``. Existing chunks from those managed families are removed when a
replacement or strip policy targets that family. XMP matching is limited to
``iTXt`` chunks using the ``XML:com.adobe.xmp`` keyword.

All unrelated chunks are preserved. Bytes following the terminal ``IEND`` are
preserved as part of the kept terminal range.

WebP
----

The WebP edit path requires a valid RIFF/WebP stream whose RIFF size consumes
the input bytes.

Prepared ``EXIF``, XMP, ``ICCP``, and bounded ``C2PA`` chunks replace
existing chunks from the same managed family. Unrelated chunks are preserved.
When EXIF, XMP, or ICC is present after rewrite, OpenMeta patches the existing
``VP8X`` feature flags to match the final metadata state.

Prepared WebP ``EXIF`` chunks carry the TIFF byte stream directly. They do
not include the JPEG APP1 ``Exif\0\0`` preamble.

Prepared transfers require an existing ``VP8X`` chunk for EXIF, XMP or ICC
edits. The separate :doc:`named creation API <creation>` can add that
header for a single bare VP8 or VP8L frame. It checks the canvas and
preserves the compressed bytes and the VP8L alpha hint.

JP2
---

The JP2 edit path requires a valid JP2 signature box and file-type box.

For a ``jp2`` major brand, image edits write typed EXIF and XMP to
top-level UUID boxes. The EXIF UUID ``4a706754-6966-6645-7869-662d3e4a5032``
contains a TIFF header and its data. The XMP UUID
``be7acfcb-97a9-42e8-9c71-999491e3afac`` contains the complete packet.
OpenMeta replaces matching UUIDs and native ``Exif`` or XMP ``xml`` boxes
for the selected family. It leaves unrelated XML, unknown UUIDs, IPTC
and GeoTIFF boxes in place. A photographic EXIF overlay excludes the
mapping TIFF inside the GeoJP2 UUID, even if the map has matching tags.

Use ``prepare_metadata_for_target`` to build typed blocks. If you construct a
``TransferBlockKind::Exif`` block for ``jp2:box-exif`` directly, start its
payload with a four-byte big-endian offset measured from the end of that
field. Use ``00 00 00 00`` followed by TIFF, or ``00 00 00 06`` followed by
``45 78 69 66 00 00`` and TIFF. The serializer uses the second form.
The JP2 editor removes the offset and any EXIF prefix when it writes the
UUID. Supply the complete packet for a ``TransferBlockKind::Xmp`` block
on ``jp2:box-xml``.

The encoder handoff and boxed JPH edits keep ``jp2:box-exif`` and
``jp2:box-xml`` framing. A caller supplying a raw box with
``TransferBlockKind::Other`` also retains its requested four-character
type. Inspect the final file to identify the on-disk carriers. The
emitter summary describes the prepared blocks.

The same box edit path accepts boxed JPH sources. It preserves codestream
bytes without decoding them. Raw J2K/J2C codestreams require a host-supplied
container and are not inputs to this edit path. A preserved zero-length box
stays last; new metadata is inserted before it. Extended sizes and truncated
UUID headers are checked before any edit output is produced.

For a ``jp2`` image, OpenMeta can relocate a top-level fragment table
(``ftbl``) with one fragment list (``flst``). Each fragment must have a
positive length and refer to bytes in a single retained ``jp2c`` or ``mdat``
payload in the same file. The editor updates each file offset after
placing the new metadata. Fragment lengths and media bytes stay intact.

The editor accepts up to 1,024 tables occupying at most 4 MiB in total.
It checks up to 262,144 fragments and 65,536 retained media boxes.
A table can have zero entries. Put the last table at EOF if its fragment
list extends to EOF. The editor keeps that table last.

External references, a data reference table alongside a fragment table,
a top-level ``cref`` or ``j2cx``, and unsupported nested tables stop the edit.
See `ITU-T T.801, Annex M <https://www.itu.int/epublications/publication/itu-t-t-801-v3-2023-08-information-technology-jpeg-2000-image-coding-system-extensions>`_ for
the fragment list format.

OpenMeta checks the ICC profile against the image channels when editing ``colr``.
Changing metadata retires stale content credentials. If privacy filtering
would leave an existing unhandled carrier, the edit stops before writing.

On compatible transfers from TIFF, the JP2 colour box carries the selected
primary ICC profile. OpenMeta omits the primary ICC tag from the embedded
EXIF block. A clean, unambiguous native TIFF profile can retain its original
bytes when its decoded contents agree with the selected typed ICC entries.
Edited ICC entries use the ICC serializer.

ICC update uses the bounded ``jp2h/colr`` route. OpenMeta rewrites the
existing ``jp2h`` box to replace existing ``colr`` children with the prepared
ICC ``colr`` payload, while preserving unrelated ``jp2h`` children. If no
``colr`` child exists, the prepared ``colr`` child is inserted. The contract
requires one existing ``jp2h`` box and does not synthesize a new ``jp2h`` box.

JXL
---

The JXL edit path requires a valid JXL container. When a file, snapshot or
CLI edit supplies raster facts, OpenMeta checks the still-image codestream
before writing. Use stored width and height before applying orientation.
OpenMeta checks orientation, sample count, depth and sample format for
gray and RGB images with at most one full-resolution alpha channel. This
check rejects preview headers, animation, TIFF layout claims, and EXIF
ColorSpace claims. The codestream contains the destination orientation and
color. Metadata edits preserve its bytes.

The writer manages ``Exif``, XMP ``xml``, ``jumb`` and ``c2pa`` boxes. An edit
that changes metadata retires stale content credentials, including when it
replaces ordinary JUMBF. A source credential alone cannot remove an unrelated
vendor box. Use ``--jumbf-policy drop`` to remove generic JUMBF explicitly.
A removal that has nothing to remove preserves the original file.

With Brotli support, OpenMeta reads the real type of a compressed ``brob``
box. A snapshot can identify a compressed ``jumb`` as generic until it
decompresses the description. Before copying a box, the writer restores its
root header and checks the label. Prepared metadata boxes are uncompressed.
The ``jxl:icc-profile`` operation is available to encoders only.

EXIF or XMP replacement, addition, or removal also removes any JPEG bitstream
reconstruction box (``jbrd``). Exact reconstruction can depend on the
original metadata bytes. The edited file retains the JPEG XL codestream for
decoding.

HEIF / AVIF / CR3
-----------------

For an existing HEIC or AVIF with supplied raster facts, resolve the primary
item and its associated properties before publishing an edit. The directly
coded profile uses one local image extent and an HEVC ``hvc1`` or AV1 ``av01``
item. Stored width and height agree with ``ispe`` and describe the raster
before the clean aperture, rotation, and mirror. A supported clean aperture
has integer dimensions and lies on the pixel grid within the stored raster.
EXIF orientation claims must agree with the primary item's rotation and
mirror, in property association order.

Sample count and unsigned integer depth describe the coded primary item.
An auxiliary alpha item retains its own sample properties. If present,
``pixi`` must agree with the coded samples. The preflight returns Unsupported
for a derived primary, a layer-selected image, TIFF layout claims, or an
explicit EXIF ColorSpace claim. The existing metadata-only writer remains
available for supported item graphs when the host supplies no raster facts.
Hosts should retain destination color signaling for rendered-image transfer.

An HEIC or AVIF EXIF/XMP replacement keeps items whose ``cdsc`` references
describe secondary images. A shared item keeps its payload and secondary
references while the replacement describes the primary image.

For a privacy edit, each enabled EXIF and XMP carrier in the destination
needs a replacement or explicit removal. Use ``--remove-missing exif`` and
``--remove-missing xmp`` independently when the donor lacks those values.
If an item must stay for another image, OpenMeta refuses a privacy edit
that would keep the selected metadata. Disabled carriers remain untouched.
An empty edit preserves the original bytes, including credentials.

A camera CR3 stores EXIF in Canon records. OpenMeta reads ``CMT2`` as
``exififd`` and ``CMT4`` as ``gpsifd``. Camera EXIF is read-only. An EXIF
replacement or removal stops the edit. To update a single existing XMP
UUID, disable EXIF and supply only a replacement XMP packet that fits
the reservation. OpenMeta fills unused bytes with spaces and preserves
every byte outside the packet, including ``CTBO``, the preview and the raw
samples. It suppresses automatic donor EXIF projection for that request.
Existing XMP supplied by the caller can still contain camera properties.
A missing or ambiguous packet, removal of the camera packet and a larger
replacement are unsupported. Disabling EXIF leaves any camera GPS intact.

For HEIF and AVIF, the editor compacts the retired item extents in ``idat``
and clears their exclusive byte ranges in ``mdat`` without moving other
samples within it. It adjusts retained absolute and relative locations,
including absolute offsets into ``idat``. A shared byte range or an
unresolved location stops the edit. Clearing old metadata cannot erase
unreferenced copies left by earlier tools. Changed files lose stale
C2PA manifests. Other JUMBF items follow the selected transfer policy.

When a larger or smaller ``meta`` moves movie samples, the editor updates
self-contained ``stco`` and ``co64`` offsets for the affected media boxes.
Fragmented movies, external tracks, offsets outside media payloads and
32-bit offsets that would overflow stop the edit. A movie with metadata
to clear in ``mdat`` also stops the edit because sample ownership is uncertain.
Item allocation skips entity group IDs. XMP MIME parameters such as
``charset=utf-8`` do not change the item family.

For other targets without a foreign top-level ``meta`` box, OpenMeta writes one
metadata-only top-level ``meta`` box using the public bounded contract. That
box can contain prepared Exif, XMP, JUMBF, C2PA, and ICC ``colr`` property
payloads. A prior OpenMeta-authored metadata ``meta`` box is removed and
replaced by the newly prepared box.

When the target already has a foreign top-level ``meta`` box, OpenMeta does
not append a second competing ``meta`` graph. For parseable HEIF/AVIF-style
item graphs it merges, replaces, or strips bounded Exif/XMP/JUMBF/C2PA
metadata items in the existing ``meta`` by extending ``iinf``, ``iloc``,
``idat``, and ``iref`` with ``cdsc`` references to the primary item. This
constrained merge requires a single parseable ``iinf``, ``iloc`` version
0/1/2, ``pitm``, and at most one ``idat``. When inserted metadata needs an item
ID wider than 16 bits, OpenMeta upgrades the rebuilt ``iloc`` to version 2,
emits ``infe`` version 3 for those inserted items, and uses ``iref`` version 1
for the corresponding ``cdsc`` references. If the existing graph has exhausted
the usable 32-bit item-id space or mixes item-table shapes outside this bounded
contract, the edit fails instead of truncating IDs.

Newly inserted metadata item payloads are appended to the rebuilt ``idat``
payload. To preserve broad reader compatibility, their ``iloc`` records keep
construction method 0 and use absolute file-offset extents. Compact valid
graphs with an omitted offset field or offset/length fields too narrow for the
inserted payloads are normalized to explicit 32-bit fields. Omitted extent
lengths are rejected because their source-to-end semantics cannot be preserved
safely when the graph grows. When all retained self-contained item locations
can be represented as absolute extents, OpenMeta compacts the rebuilt ``iloc``
base-offset field width to zero for simpler reader compatibility.

Retained foreign item locations are supported when they use construction
method 0 with file offsets, or construction method 1 with offsets into an
existing ``idat``, with data reference index 0 or an explicitly parsed
self-contained version-0 ``dinf``/``dref`` ``url `` or ``urn `` entry.
Construction method 2 is supported only when the retained item has parseable
``iref`` ``iloc`` references, using explicit extent indexes or reference
order, and every referenced item is also retained with a supported local
location and a validated self-contained data reference. Non-self-contained data references,
missing method-2 references, removed referenced items, and other construction
methods fail as unsupported instead of being rewritten by guesswork.

Since 0.6.2, a method-2 reference can pass through one further method-2 item
before ending at method 0 or 1. This nested form requires nonzero explicit
lengths, bounded logical slices and physical terminal ranges. Cycles, a third
method-2 level, missing/removed targets and unsupported references reject
before output. Nested validation shares a limit of 2^20 lookup and extent
visits; exhaustion returns ``LimitExceeded`` before output. It does not
materialize item bodies. Validated self-contained method-0 file offsets also
rebase when replacing ``meta`` moves their source bytes.
Ordered ``iloc`` references preserve repeated target IDs so extent indices
continue to select the same source slices.

When exactly one removed managed item and one inserted item belong to the same
Exif, XMP, JUMBF, or C2PA family, OpenMeta remaps that item ID in retained
``iref`` relation endpoints, version-0 ``grpl`` item-group members, and
``ipma`` associations. A strip operation has no replacement, and multiple old
or new items make the mapping ambiguous; in both cases references to removed
item IDs are deleted rather than redirected by guesswork. Unrelated relations,
groups, properties, and associations remain unchanged.

If a supported foreign ``iprp`` contains multiple valid ``ipma`` boxes,
OpenMeta merges their entries by item ID and emits one deterministic
consolidated ``ipma`` in first-seen item and property-association order.
Repeated property associations are deduplicated, and the association remains
essential when any source table marks it essential. Every input table is
validated before output is produced; malformed tables, unsupported versions,
aggregate table, entry, or association overflow fail the complete edit instead
of producing a partial graph. Multiple competing ``ipco`` property containers
remain unsupported.

For bounded ICC transfer, OpenMeta removes prior ICC ``colr/prof`` and
``colr/rICC`` properties from ``iprp/ipco``, compacts/remaps existing ``ipma``
associations, appends the transferred ``colr/prof`` property, and associates it
with the primary item and any retained item that previously referenced one of
the replaced ICC properties. If the replaced association was marked essential,
the transferred ICC association keeps that bit. Arbitrary non-ICC property
replacement and broader BMFF scene/property graph rewriting remain out of
scope.

For explicit primary ICC removal in supported still HEIF and AVIF files,
OpenMeta detaches the primary item's ICC associations. It preserves profiles
still associated with other items and keeps non-ICC color properties. Exact
package validation checks the primary item's associations before publishing
the output. See :doc:`icc_removal` for the edit contract.

If sidecar-only writeback asks to strip embedded XMP, OpenMeta can remove XMP
from its own OpenMeta-authored metadata ``meta`` box and from parseable
foreign top-level ``meta`` item graphs that satisfy the same bounded
primary-item contract. Foreign graphs without ``pitm``, with unsupported
``iloc``, with multiple competing item tables, or otherwise outside that
bounded shape are reported as unsupported instead of being guessed.

Photoshop PSD v1
----------------

Use ``TransferTargetFormat::Psd`` with an existing PSD v1 document.
Supply the actual dimensions, channel count, depth and sample format
when known. For a manually prepared bundle, call
``validate_transfer_target_image_spec_for_edit`` with the target bytes
and the same specification before execution. OpenMeta does not create a
new PSD image or edit PSB documents.

Grayscale and RGB documents accept 8-bit or 16-bit unsigned samples or
32-bit floating-point samples and at most one extra channel. Bitmap mode
requires one 1-bit channel with no color mode data. Indexed mode requires
one 8-bit channel and a 768-byte palette. Both modes reject replacement
ICC profiles.

The editor checks the resource section, layer and mask extent and
composite framing. It verifies raw extents and RLE row lengths. ZIP and
ZIP prediction payloads must be nonempty and remain opaque. Color mode
data, layers, masks and composite bytes stay unchanged. EXIF edits clear
the alternate EXIF resource. IIM edits clear the stale IPTC digest.

EXR
---

OpenMeta can prepare flat text or typed, per-part EXR metadata for a
host writer. The writer owns the file, including preservation of existing
attributes and pixel layout. See :doc:`transfer_projection`.

``StandardWithText`` keeps representable values and reports omitted fields.
It allows up to 4,096 attributes. Use ``Strict`` to reject an incomplete
projection. A JPEG comment can contain control bytes even when the reader
classified it as ASCII. The ``comment`` attribute uses the same ``0x`` hexadecimal
form as a byte string in that case. Printable comments remain plain text.

One important host use case is late-bound EXR metadata. Streaming tile or
scanline writers sometimes only know a value after pixel data is finished,
for example ``total_compute_time``. The safe fast design is a fixed-size
reservation/patch contract: reserve a typed attribute, such as a ``double``,
before writer construction, then patch exactly those value bytes after close.
That operation remains owned by the host EXR writer for the current roadmap.
OpenMeta supplies the prepared attribute value but does not patch an existing
EXR file; variable-length header changes could otherwise require moving later
file structures.

Non-Goals
---------

The writer contract does not promise:

- arbitrary metadata editing for every carrier a format can contain
- preserving byte offsets of rewritten TIFF-family structures
- rewriting arbitrary existing BMFF item/property graphs
- synthesizing missing JP2 ``jp2h`` or WebP ``VP8X`` structures
- file-level EXR metadata rewrite
- signed C2PA rewrite or trust-policy parity beyond the bounded staged
  handoff paths

Grouped timestamp editing in 0.7.0
----------------------------------

TIFF/BigTIFF editing consumes bounded primary IFD0 and ExifIFD timestamp
removal lists. An explicit ExifIFD merge mode preserves unspecified destination
records during dirty timestamp edits. Accepted date owners control companion
absence even when native source keys were missing. Invalid manual lists and
replacement/removal conflicts reject before output. Fresh emit/codec consumers
reject removal-bearing bundles. Development ABI label 4 remains unfrozen;
matching consumers rebuild. Snapshot v1 remains unchanged. See :doc:`migration_0_7` for authority and scope.

Capture and lens editing in 0.7.1
---------------------------------

The same bounded ExifIFD removal and merge mode also covers ExposureTime,
FNumber, ISO/sensitivity, Flash, FocalLength and lens make/model/serial. Dirty
selected native values and deletion intents preserve unspecified destination
fields. Basic ISO owns only its base tag; full sensitivity owns the validated
seven-tag group. Omission preserves values. Retained external MakerNotes keep
their original bytes and offsets. No MakerNote interpretation or private offset
repair is added. See :doc:`migration_0_7`.

GPS destination editing (0.8.0)
-------------------------------

Prepared bundles carry bounded GPS value removals and merge authority through
TIFF/BigTIFF edit, stream and package paths. Omitted destination fields survive;
GPSVersionID cleanup depends on final destination contents. Active version
conflicts fail before output. See :doc:`migration_0_8` for scope and rebuild rules.

Shared target-profile validation in 0.8.13
------------------------------------------

Opt-in primary-image checks share host facts across creation, typed editing and
canonical serialization. Default detached behavior remains available. Public
option layouts grow under unfrozen ABI 4; rebuild matching headers and binaries.
See :doc:`target_profile_validation` for the contract and limitations.
