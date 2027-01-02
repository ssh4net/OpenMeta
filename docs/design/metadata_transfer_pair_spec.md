# Still-image metadata transfer by source and destination

Draft product specification and coverage estimates for OpenMeta C++ 0.8.43.
The contract below defines acceptance for each pair. Evidence also records
the 0.8.35 baseline at commit `1acd1c3`.

## Scope

- Sources are Camera RAW, TIFF, Photoshop PSD, and OpenEXR. JPEG is included
  as a reference source because it exercises the common photographic metadata
  families and has an established read and write path.
- Destinations are JPEG, JP2, JPH, PNG, TIFF, EXR, PSD, WebP, JPEG XL, BMP,
  Netpbm, HEIC, AVIF, and DNG. `EXR` denotes OpenEXR. The first profile targets
  a primary still image with a known image, page, part, or item association.
- A host encoder creates new image pixels and supplies their actual properties.
  For existing images, the host or the edit planner obtains those properties
  from the existing image. This specification covers OpenMeta metadata
  preparation, embedding, and readback.
- Every pair targeting a rendered image uses the rendered export rules.
  Metadata-only editing of an existing image uses that image's actual facts.
  Compatible RAW transfer to DNG has its own rules below. Additional profiles
  for image sequences, arbitrary multi-image graphs, deep EXR, and layered
  document reconstruction need separate acceptance evidence.

## Metadata authority

| Class | Source of truth | Transfer rule |
| --- | --- | --- |
| Capture facts | Selected source capture and its associated EXIF, XMP, or native attributes | Keep supported capture date, offset and subseconds, camera, lens, exposure, and geographic capture facts when relevant and permitted by the host's privacy policy. Preserve their precision and original meaning. |
| Descriptive and editorial data | Explicit edit followed by the configured source and destination provider order | Transfer applicable titles, descriptions, creators, rights, keywords, and supported IPTC properties. Select localized values and preserve equivalent groups using their documented rules. Map IIM to XMP where the destination uses XMP. Report any loss of structure, precision, or encoding. |
| Raster facts | Encoded destination and its selected primary image | Derive stored dimensions, component count, per-component precision, integer or float representation, packing, alpha, photometric interpretation, compression, and layout from the destination. Preserve authoritative existing destination fields during metadata-only editing. |
| Display geometry | Actual output crop, resampling, and orientation | Keep stored dimensions distinct from the displayed dimensions. If the encoder physically reorients the raster, set the intended neutral orientation wherever required and remove conflicting aliases. Transform image-bound coordinates only with known source-to-target geometry. Otherwise omit those coordinates from the active output. |
| Color and HDR | Output color transform, encoder, and the intended rendering | Use the ICC profile, color encoding, chromaticities, transfer function, range, and HDR declarations that describe the output. Reuse a source ICC profile only when the host establishes that it still applies to the encoded output. A matching profile data-color-space signature alone is insufficient. Use the destination's native precedence rules and reject conflicting active color declarations. |
| Storage and dependent data | Output writer, offsets, and encoded media | Generate pointers, lengths, strip or tile layout, chunk flags, checksums, sample digests, and references from the actual output. Retain an existing preview or auxiliary record only when its relationship is valid. Replace or omit stale derivatives. |
| RAW and private processing data | Identified data plane and processing stage | Handle CFA, levels, matrices, opcodes, motion/thermal fields, lens corrections, and MakerNotes according to their documented applicability. Drop RAW processing state from rendered exports. Keep private data in a compatible transfer only with explicit bounds on layout, offsets, and interpretation. |
| Provenance and authentication | Actual derivation and final bytes | Keep attributable source history as history. Update output-instance identifiers where applicable. Revalidate any retained authenticity binding. Generate any new signed claim against the final output. |

Use the rules in the [writer target contract](../writer_target_contract.md),
[XMP synchronization policy](../xmp_sync_policy.md), and
[descriptive reconciliation contract](../descriptive_reconciliation.md).
Use the [CIPA Exif and Exif-for-XMP standards](https://www.cipa.jp/e/std/std-sec.html),
[IPTC mapping guidelines](https://www.iptc.org/std/photometadata/documentation/mappingguidelines/),
and [ICC specifications](https://www.color.org/icc_specs2/) for the wire
representations and cross-family meaning.

### Required output checks

1. Select the source capture and destination primary image. Keep capture
   metadata from embedded thumbnails, previews, unrelated images, and EXR
   parts in their own scope.
2. Obtain authoritative output facts. When both host facts and decoded target
   facts are available, check agreement before writing. The target encoder owns
   mandatory header and codestream fields. OpenMeta can consume a subset of
   those facts through `PrepareTransferRequest::target_image_spec`.
3. Reconcile portable metadata by field and carrier. Omit an optional
   image-dependent field when its target value is unknown or its representation
   is inapplicable. Reject conflicts in required or explicitly requested
   metadata. Keep omission, an explicit deletion, and a failed conversion
   distinguishable. Retain unrelated valid target fields when performing a
   selective edit.
4. Validate the candidate and the assembled output. Read back the target
   carrier and its encoding. Compare active metadata to target raster facts
   and applicable output profile requirements. For existing-image editing,
   verify that all media payloads and unmanaged structures are preserved and
   all affected references still resolve. Publish only after the operation
   meets the selected contract.

The metadata value type and raster sample precision are independent. An
8-bit JPEG can legitimately store an EXIF orientation as a 16-bit SHORT.
For a 14-bit mosaic RAW rendered to that JPEG, derive sample precision from
the JPEG SOF and omit TIFF raster-layout or compression tags where the JPEG
profile forbids them. A descriptive tag about the original capture may retain
its original value and scope. The project currently validates bounded logical
EXIF profiles. This pair contract also requires file-level comparison to the
encoded image. [Target-profile validation](../target_profile_validation.md)

Apply this check to every active representation, including values regenerated
in XMP from EXIF and values preserved from source XMP. A source auxiliary
IFD's width, depth or compression belongs to that auxiliary image. Require a
verified matching target auxiliary image before writing those facts in a
target auxiliary scope. Exclude them from primary-image aliases.

## Source profiles

| Source | Metadata to select | Source-specific safeguards |
| --- | --- | --- |
| Camera RAW | Capture EXIF and GPS, timestamps, understood vendor values with explicit provenance, embedded or explicitly selected XMP and IPTC, and source color information when applicable | Distinguish TIFF-based camera files and DNG from CR3 item graphs and native wrappers such as RAF, X3F, MRW, and CRW. Qualify each by family and source profile. Identify the actual capture plane. Use preview metadata only with a documented role. Preserve unknown vendor payloads in the source or archive. |
| TIFF | Primary IFD or selected page, ExifIFD, GPS, IPTC-IIM, XMP, ICC, and qualified Photoshop resources | Resolve primary/page/SubIFD scope before selection. Capture and editorial data can travel from that image. Keep offsets, codecs, channel and sample layout, and page associations as source context. TIFF with eligible camera data uses the RAW compatibility profile for that plane. |
| PSD | Capture and editorial metadata from recognized image resources, XMP, and ICC, with the document or selected composite identified | Keep layer and mask semantics separate. Transform clipping paths and regions only with known output geometry and a supported target representation. A rendered composite gets the color encoding and dimensions of the actual rendition. |
| EXR | Selected part's appropriate capture and descriptive attributes, for example owner, comments, capture time, exposure, and GPS where recognized and correctly mapped | Preserve evidence of attribute name, type, and part. Use the selected part's data window and display window for source geometry. Treat channel and scene-linear color description as source context when producing a different image representation. |
| JPEG | Primary image EXIF, XMP, ICC, IPTC and recognized APP resources | Use the primary image rather than a preview IFD or other image in an aggregate file. Keep original capture fields separate from JPEG encoding, APP layout, and original color declarations. |

Reader scope and source-bound processing rules are documented in
[metadata support](../metadata_support.md),
[RAW read parity](../raw_read_parity_plan.md), and the
[writer target contract](../writer_target_contract.md).

## Destination profiles

The carriers below describe the intended product contract. Implementation and
evidence are scored separately in the matrix. Where native IIM is unavailable
or unsuitable for a field, use the equivalent supported XMP property or an
explicit sidecar request. A sidecar describes the target rendition's active
metadata and records any retained source facts with their original meaning.

| Destination | Portable metadata delivery | Target-owned facts and required checks |
| --- | --- | --- |
| JPEG | EXIF and XMP APP1, ICC APP2, IPTC-IIM in Photoshop APP13 | Read frame dimensions, precision, and components from SOF. Honor the selected EXIF/JPEG profile and orientation. Preserve the scan stream for metadata-only edits. Keep APP sizes and split rules valid. [CIPA Exif](https://www.cipa.jp/e/std/std-sec.html) and [ITU-T JPEG](https://www.itu.int/rec/T-REC-T.81/en) |
| JP2 | EXIF and XMP through a qualified box or UUID convention, ICC through a legal `jp2h/colr` method | Check `ihdr` and per-component `bpcc` where applicable against the codestream. Check `colr`, component/channel mapping, and the JP2 brand and profile. Qualify both literal and UUID carrier handling in the chosen consumer. [ITU-T T.800 Annex I](https://www.itu.int/ITU-T/recommendations/rec.aspx?lang=en&rec=15939) |
| JPH | Qualified JP2-style metadata box routes using the JPH profile | Check JPH brand and HTJ2K codestream. Apply the JPH-specific `colr` and unknown-color rules. An extension or a shared box parser alone does not qualify the profile. [ITU-T T.814 Annex D](https://www.itu.int/rec/dologin_pub.asp?id=T-REC-T.814-201906-I%21%21PDF-E&lang=e&type=items) |
| PNG | `eXIf`, XMP in `iTXt`, and output ICC in `iCCP` when appropriate | Validate IHDR dimensions, bit depth, color type, compression method, and ordering. For indexed PNG, IHDR bit depth describes palette indices. Keep active color chunks consistent with the intended rendering. Verify chunk lengths and CRCs. [W3C PNG](https://www.w3.org/TR/png/) |
| TIFF | Native IFD/ExifIFD/GPS, IIM, XMP, and ICC | Use the target IFD's dimensions, per-sample precision and format, photometric interpretation, planar organization, compression, extra samples, and actual strip or tile references. Check Classic TIFF or BigTIFF and the selected byte order. [Adobe TIFF 6.0](https://helpx.adobe.com/camera-raw/desktop/dng-and-file-formats/digital-negative.html#tiff-specifications) |
| EXR | Host-owned native header attributes. OpenMeta prepares flat text or typed per-part camera and native attributes for emission | Use per-part channel types and sampling, data and display windows, native compression, line order, and the correct color declaration. Use typed attributes through the host path where a standard attribute requires a type other than string. Keep structural and pixel-rendering attributes under encoder authority. [OpenEXR attributes](https://openexr.com/en/latest/StandardAttributes.html) |
| PSD | EXIF, XMP, IIM, and ICC in suitable Photoshop image resources | Validate document dimensions, depth, color mode, channels, and resource lengths and padding. Compression belongs to the actual image or channel data. Preserve layer/mask and composite data as configured for the edit. [Adobe PSD specification](https://www.adobe.com/devnet-apps/photoshop/fileformatashtml/) |
| WebP | `EXIF`, `XMP `, and `ICCP` chunks | Check actual VP8 or VP8L encoding, canvas, alpha, RIFF lengths, chunk order, and `VP8X` flags. The encoded image supplies pixel facts. [Google WebP container specification](https://developers.google.com/speed/webp/docs/riff_container) |
| JPEG XL | Container `Exif` and `xml ` boxes, including supported `brob` wrappers. Output ICC or color encoding is provided through the codec | Check dimensions, sample and extra-channel facts, color, and orientation against the codestream. Codestream orientation takes precedence over EXIF. Preserve the codestream and its ordering during a metadata edit. [libjxl container and codestream documentation](https://libjxl.readthedocs.io/en/latest/api_decoder.html) |
| BMP | Optional embedded output ICC in a suitable V5 header. Use a sidecar for portable descriptive metadata | Validate dimensions, orientation convention, bits per pixel, masks/palette, actual compression, and V5 profile extent. A 24-bit RGB BMP commonly has three 8-bit components. Prefer an embedded profile over a machine-local linked profile. [Microsoft BITMAPV5HEADER](https://learn.microsoft.com/en-us/windows/win32/api/wingdi/ns-wingdi-bitmapv5header) |
| Netpbm | XMP sidecar for PBM, PGM, PPM, or PAM transfer under this profile | Keep the actual variant, dimensions, tuple/depth and Maxval where applicable. Binary PGM/PPM storage width depends on Maxval. Omit inherited compression or active ICC declarations in the file. Treat comments as comments. [Netpbm format specification](https://netpbm.sourceforge.net/doc/ppm.html) |
| HEIC | EXIF and XMP on the intended HEIF image item, output color on the correct item property | Resolve a primary item or derived primary image and its coded components. Check dimensions, sample representation, codec/color properties, crop and transforms for their actual scope. Preserve unaffected media, auxiliary associations, and references. [MPEG HEIF](https://www.mpeg.org/standards/MPEG-H/12/) and [MIAF](https://www.mpeg.org/standards/MPEG-A/22/) |
| AVIF | EXIF and XMP on the intended image item, suitable ICC and/or parameterized color on that item | Check AV1 configuration, coded data, dimensional and pixel information, color properties, transform and auxiliary links, and applicable AVIF profile. Preserve unrelated media and associations. [AOMedia AVIF specification](https://aomediacodec.github.io/av1-avif/) |
| DNG | TIFF-family portable metadata on a conforming DNG target. RAW-specific metadata follows the compatibility profile below | Select the actual RAW IFD or target rendition. Check DNG profile and version, photometric mode, bit depth and sample format, compression, target offsets, and data-plane/calibration dependencies. [Adobe DNG specification](https://helpx.adobe.com/content/dam/help/en/camera-raw/digital-negative/jcr_content/root/content/flex/items/position/position-par/download_section_733958301/download-1/DNG_Spec_1_7_1_0.pdf) |

Example checks include stripping a stale TIFF compression assertion on a PPM
export, preserving a JPEG SOF's 8-bit precision when the capture came from a
16-bit TIFF, and using a new output RGB profile when converting a CMYK PSD to
an RGB PNG. For EXR-to-JPEG, require the host's tone mapping and output color
description. For HEIC or AVIF, compare the primary item's stored and presented
geometry after the selected item transforms.

### Compatible DNG export

Use a pre-existing conforming DNG or a conforming DNG assembled by the host.
The host identifies the selected mosaic CFA or LinearRaw data plane, sample
domain, crop, and encoding. Carry calibration, black/white levels, CFA pattern,
linearization and opcodes only when they still apply. Recompute dependent
offsets, digests, and storage information for the produced file. A source
with rendered pixels can contribute portable metadata to an appropriate DNG
target while the target retains its own RAW header and calibration. Treat
creation of a new CFA or LinearRaw primary from already rendered values as
outside this export profile. A qualifying DNG needs a valid backing container
and image plane. [Existing DNG target contract](../writer_target_contract.md)

## Photographic readback in 0.8.70

One Nikon NEF, a camera TIFF, a PSD v1, a JPEG with a replacement frame
and an OpenEXR image with added capture attributes supplied the source
metadata. Each source ran against one encoded profile per destination.
The test used 55 embedded edits, 10 BMP or Netpbm sidecars and five EXR
files written by the host from prepared attributes. DNG tests used a
separate existing LinearRaw target. They cover metadata editing on that
target and give no evidence of RAW pixel conversion.

All 70 cases retained the target image data and passed their output checks.
The 65 file and sidecar routes refused a contradictory width and left the
previous output intact. The EXR host owned the other five image layouts.

The source inventory contained 2,117 field and destination combinations.
Eight camera make or model values belonged to the existing DNG target.
For the other 2,109 cases, readback used ExifTool 13.68 and the EXR host.

| Source policy | Source values retained | Remaining differences |
| --- | ---: | --- |
| Include existing XMP with default precedence | 2,087 | 13 modification dates and nine creation times on the PSD routes |
| Prefer existing XMP on those PSD routes | 2,100 | Nine creation times on targets without native IIM |

The PSD has minute-precision XMP modification time with a zone and a
second-precision EXIF time without a zone. Its IIM creation time also has
a zone absent from the Photoshop XMP date. In a separate trial the host
selected the IIM zone for the matching local creation time and preferred
existing XMP. All 13 routes retained that choice. This changed 13 source
XMP values and is excluded from the original-value counts above.
Report the choice to the caller when both sources matter.

These measurements apply to the selected fields and profiles. They leave
other camera families, layouts and field combinations open.

## Current pair coverage

The 0.8.43 percentages below estimate how much of this contract has an
implementation and evidence. The unit is readiness of the specified workflow. Field
retention and independent profile qualification have their own checks below.

| Destination | Camera RAW | TIFF | PSD | EXR | JPEG reference | Available destination route |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| JPEG | 80% | 80% | 70% | 60% | 80% | Embedded edit and metadata emission |
| JP2 | 70% | 70% | 60% | 60% | 70% | Boxed edit with header and codestream checks. RGB and grayscale target readback. |
| JPH | 70% | 70% | 60% | 60% | 70% | Boxed HTJ2K edit with capability, header and codestream checks. Grayscale and RGB target readback. |
| PNG | 70% | 70% | 60% | 60% | 70% | Bounded chunk edit with still-image IHDR preflight |
| TIFF | 80% | 80% | 70% | 60% | 80% | Classic TIFF and BigTIFF metadata edits |
| EXR | 50% | 50% | 50% | 50% | 50% | Host emission through the EXR adapter |
| PSD | 80% | 80% | 70% | 60% | 80% | Existing PSD v1 document resource edit with raster and section checks |
| WebP | 70% | 70% | 60% | 60% | 70% | Existing VP8X edit with still-image frame preflight |
| JPEG XL | 70% | 70% | 60% | 60% | 70% | Boxed still-image edit with codestream checks and a separate encoder ICC handoff |
| BMP | 70% | 70% | 60% | 60% | 70% | Portable XMP sidecar with raster preflight. Separate native ICC edit on supported V5 bitmaps. |
| Netpbm | 60% | 60% | 50% | 50% | 60% | Portable XMP sidecar with P1–P7 raster and extent preflight |
| HEIC | 70% | 70% | 60% | 60% | 70% | Direct HEVC primary raster checks and bounded item-graph edits |
| AVIF | 70% | 70% | 60% | 60% | 60% | Direct AV1 primary raster checks and bounded item-graph edits |
| DNG | 80% | 80% | 70% | 60% | 80% | Bounded TIFF-family edit of an existing DNG, with primary RAW IFD validation |

The 0.8.36 CR2 and RAF checks raise the JPEG and TIFF Camera RAW estimates
to 80%. The evidence is limited to the tested capture sources and output
profiles. The JPEG and TIFF preflight protects their specified raster facts.
Independent pair qualification covers the other mandatory checks below.

The 0.8.37 NEF, ARW, and DNG checks expand the JPEG and TIFF evidence and
raise the Camera RAW estimates for PNG and WebP to 70%. These checks cover
selected RGB and RGBA still images, host-supplied raster facts, and retained
destination profiles.

In 0.8.38, the same three camera sources earned 10 points for direct pair
evidence on each boxed JPEG 2000 destination. OpenJPEG decoded the JP2
outputs and OpenJPH decoded the JPH outputs. Full credit still requires
broader editorial, color, and profile coverage.

In 0.8.39, those three camera sources transferred to five encoded JPEG XL
targets in 15 combinations. The checks covered gray, RGB, RGBA, 8- and 16-bit
integer targets, codestream rotation, embedded ICC, and Display P3. ExifTool
confirmed the selected capture fields and target raster values. The JPEG XL
codestream and independently decoded pixels matched before and after editing.
This earns 10 points for direct Camera RAW to JPEG XL evidence.

In 0.8.40, the same three RAW sources transferred to three directly coded
HEIC and three directly coded AVIF targets in 18 combinations. The checks
covered 8- and 10-bit samples, rotation, HEIC clean apertures, primary ICC
and nclx, and alpha or thumbnail items. ExifTool confirmed the selected
capture fields and target raster values in EXIF and XMP. Media payloads,
item properties, secondary metadata, ICC bytes and decoded pixels matched.
Additional controls rejected incorrect host raster claims, verified the
actual AV1 frame size below its sequence limits, and preserved a HEIC grid
through a metadata-only edit. Each direct Camera RAW pair earns 10 points
for this evidence.

In 0.8.41, two PSD v1 documents transferred to 8-bit JPEG and 16-bit TIFF.
The replay checked document EXIF, IPTC and XMP and verified that the rendered
targets retained their ICC and decoded samples. A typed EXR capture sample
used both destinations and kept the same destination-owned raster and color
facts. The 70% PSD estimate credits bounded document-resource reading and the
qualified photographic carriers. The 60% EXR estimate credits a narrower,
five-attribute projection from part 0 into EXIF and XMP.

The same-format EXR host replay checked an encoded two-part scanline image
through the native typed attribute adapter. Independent OpenEXR readback
verified type and part association, each part's data window, the shared
display window, channel layout, compression and decoded RGB samples. This
earns 10 points for EXR to EXR pair evidence.

Seven 0.8.41 compatible DNG transfers used original Canon, Pentax, OnePlus,
and Nikon scanner destinations. The replay included Canon CHDK DNG, Pentax
DNG, Nikon NEF and Sony ARW donors. LibRaw unpacked the mosaics and tifffile
decoded the LinearRaw samples. The target samples, encoded raw and preview
data, CFA, levels, crop, calibration and available digest remained identical.
Three contradictory host claims and a two-primary control preserved the
existing output through refusal. This earns 10 points for Camera RAW to DNG
pair evidence.

In 0.8.42, TIFF, PSD v1 and part 0 EXR metadata reached seven encoded
destinations in 21 direct checks. Targets included 16-bit PNG, lossless WebP,
JP2, 12-bit grayscale JPH, Display P3 JPEG XL and rotated HEIC and AVIF
with alpha. Independent readers checked selected capture and editorial
values, absence of stale source-encoding fields, retained color profiles
and decoded samples. Every pair also rejected a width mismatch before
replacing an existing output. TIFF earns 10 more points per destination
for direct evidence. PSD and EXR earn 60 points each on these narrower
carrier paths.

The [PSD v1 edit profile](../writer_target_contract.md#photoshop-psd-v1)
also received data from NEF, TIFF, PSD, EXR and JPEG. All five donors
used both a layered 8-bit document and a 16-bit RGB document. Checks
compared unselected resources, layer and mask data, composite bytes and
decoded images. Separate controls exercised the four managed carriers,
including exact replacement with a verified TIFF ICC profile. These
results cover document resources. Layer edits and PSB remain outside
the profile.

The 0.8.42 replay used 24 original DNG targets with strips, tiles, JPEG, JPEG XL,
uncompressed data, mosaic and linear samples, extra profiles and stored
digests. An independent decoder verified unchanged samples. The replay
recomputed the OnePlus RawImageDigest and compared stored NewRawImageDigest
values byte for byte. The Camera RAW to DNG estimate stays at 80% pending
broader semantic and profile qualification.

In 0.8.43, every listed source supplies a BMP and Netpbm sidecar.
Direct checks covered two BMP header forms and binary PBM, PGM, PPM and
PAM. The sidecar reports stored channel widths, including 1-bit PBM and
16-bit PGM. Each image retained its original bytes. Width conflicts left
the previous sidecar intact. Three BMP V5 ICC operations also preserved
decoded samples and the encoded raster. The BMP delivery score includes
that native edit route. The Netpbm score covers sidecar delivery.

TIFF, PSD and EXR each transferred to an original Pentax mosaic DNG and
a linear DNG with HDR and SDR profiles. The original RAW and preview
data, destination camera identity, calibration and profiles remained
unchanged. Width mismatch checks preserved the existing output.

Editorial replay across ten rendered destinations checked localized
titles and descriptions, ordered creators, keywords and rights. It also
covered a competing destination sidecar, native text synchronization and
GPS and personal-field omission. A native TIFF XMP packet could bypass
the generated-carrier filter through repacked EXIF. The replay checks
the final file for that alternate copy. Scores for established rendered
pairs remain unchanged pending broader source and output profile evidence.

The PSD-to-EXR host replay uses an original PSD v1 document and a
single-part half-float EXR. The host selects capture time, exposure,
aperture and ISO from OpenMeta's part 0 string batch and writes
`capDate` as a string and `expTime`, `aperture` and `isoSpeed` as
floats. It can also write an explicit custom `Artist` string.
Independent readback checks each type and value, every preexisting header
attribute and decoded samples. Invalid part selection and no-clobber
publication protect an existing output. The EXR row now has a supported
route for each source. The PSD-to-EXR estimate covers this bounded host
profile.

The Sony Bayer DNG to 12-bit grayscale JPH replay groups capture, rights
and GPS readback across EXIF and XMP. Width mismatch protects the existing
output, and GPS omission retains capture and editorial fields. The JPH
color box, codestream and decoded samples survive both edits. The
rendered transfer filter removes source DNG preview descriptors from
both carriers. The same DNG supplied capture, rights and GPS to a 16-bit
Display P3 JPEG XL file. The JPEG XL codestream, decoded RGB samples, and
ICC profile from the decoded output matched the backing file.

Additional RAW checks use Olympus ORF for 12-bit JP2 and boxed JPH
metadata transfer and Canon CR2 for a 10-bit AVIF. The checks compare the
media, decoded samples, color and active geometry and sample-depth aliases.

The rendered RAW replay also qualifies Panasonic GF5 RW2 to 16-bit RGB
JPEG XL and Samsung NX300 SRW to direct HEIC. The Panasonic replay verifies
the regenerated capture EXIF and reconciles XMP sample count and precision
with the codestream. The Samsung replay checks the exact TIFF ASCII Make
and Model and their portable XMP equivalents. Both profiles preserve the
encoded media, decoded samples and color, and reject a conflicting target
width. The RAW pair estimates remain partial across the listed families
and encoding profiles.

### How the estimates were assigned

Five groups contribute up to 20 points each. When the current workflow cannot
deliver eligible metadata from the specified source into the target, the
score is zero. Scores are rounded to 10-point steps. Evidence for a single
file, one wrapper, or one group of fields earns partial credit.

| Group | Current assignment |
| --- | --- |
| Source | 20 for established RAW, TIFF and JPEG read paths. 10 for PSD v1 document resources and the qualified EXR attribute paths. RAW file support and metadata contents vary by camera family. |
| Carriers | 20 for transfers using the qualified JPEG, TIFF, PSD and DNG native EXIF, IIM, XMP and ICC routes. 10 for narrower paths, including EXR capture projection into EXIF and XMP and the native EXR host delivery. |
| Raster facts | 10 for source filtering and explicit target facts within supported routes, including JPEG SOF, TIFF primary IFD, PSD v1 document header, PNG IHDR, WebP still frames, agreement between boxed JP2/JPH headers and codestream SIZ, and directly coded HEIC/AVIF primary raster checks. Full credit requires agreement with encoded facts across the selected profile and its conflict cases. |
| Delivery | 20 for a managed existing-file edit with encoded target evidence. 10 for EXR host emission or sidecar-only delivery. The DNG row covers the portable metadata edit path. |
| Pair evidence | 10 for direct checks from all five sources to JPEG, TIFF and PSD, and from RAW, TIFF, PSD and EXR to the seven other rendered destinations. JPEG reference checks also cover PNG, WebP, JP2, JPH, JPEG XL and HEIC. All five DNG, BMP and Netpbm source pairs have direct evidence, as do PSD to EXR and EXR to EXR. Other estimates receive 0 in this group. Full credit requires the acceptance suite below. |

For example, TIFF to JPEG scores 20 for source, 20 for carriers, 10 for
raster facts, 20 for delivery, and 10 for pair evidence, totaling 80%.

The Photoshop IRB decoder handles resources embedded in JPEG and TIFF and
document resources in PSD v1. EXR has a native header reader and a same-format
host route. Its part 0 capture mapping applies to the ten rendered
destinations with direct EXR evidence. The host can also supply authored
portable values for other supported fields.
The public target set and host contracts are in
[metadata_transfer.h](../../src/include/openmeta/metadata_transfer.h#L53),
[the transfer roadmap](../metadata_transfer_plan.md), and
[the EXR attribute contract](../sphinx/exr_metadata_contract.rst).

For JPEG XL, the encoder owns output ICC and codestream color. For JP2 and JPH,
the current writer recognizes selected UUID inputs and writes `Exif` and
`xml ` box replacements. JPH shares that route. A separate TIFF-to-RGB-JP2
control recovered the exact 480-byte selected Display P3 profile from
`jp2h/colr` with ExifTool. Its generated primary EXIF had no second ICC, and
the stored RGB samples were identical before and after the profile change.
JPH profile replacement and downstream adoption need their own checks.
A bare J2K or HTJ2K codestream
needs host framing for embedded metadata. [JP2/JPH qualification](../translation.md#jp2-and-jph-qualification-boundary)

The [BMP and Netpbm writer contract](../writer_target_contract.md#bmp-and-netpbm)
defines the output-bound sidecar profile. The BMP V5 editor manages its
embedded profile in a separate operation.

### Baseline evidence and verification

- Six rendered export probes used one original CR2, one original RAF, and
  one generated 16-bit ZIP-compressed TIFF as sources. OpenImageIO rendered
  each to 12 × 8, 8-bit JPEG and uncompressed TIFF fixtures. OpenMeta
  transferred metadata into those fixtures. ExifTool confirmed selected
  capture values and stored image facts, and OpenImageIO decoded identical
  pixel hashes before and after the metadata edit in all six cases.
- In 0.8.35, the CR2 outputs declared `539 × 356` and `16, 16, 16` for
  the primary image in XMP, matching an auxiliary source IFD. The RAF-to-TIFF
  output declared old-style JPEG compression in primary XMP despite its
  uncompressed raster. A 12-pixel JPEG accepted a caller width of 13.
- Repeating the six edits on 0.8.36 removed those stale assertions. ExifTool
  verified the applicable EXIF and XMP aliases, capture Make and original
  time, and the 8-bit, 12 × 8 primary outputs. JPEG scan bytes and TIFF pixel
  strips matched before and after each edit, as did the decoded pixel hashes.
  Contradictory JPEG dimensions and TIFF compression failed before replacing
  the output files.
- The 0.8.37 batch used original Nikon NEF, Sony ARW, and Pentax DNG metadata.
  Their embedded previews supplied target pixels for a resized 8-bit JPEG,
  uncompressed and ZIP 16-bit TIFF, 8-bit RGB and 16-bit RGBA PNG, and lossy
  RGB and lossless RGBA WebP. The output preserved capture metadata, the
  destination ICC, encoded media payloads, and independently decoded pixel
  hashes. Nikon and Sony rotation was baked into the target pixels. Four
  contradictory PNG and WebP requests preserved existing output files.
- In 0.8.38, three original camera sources supplied capture metadata to eight
  JP2 and six JPH targets. Each pair exercised literal boxes, recognized UUID
  boxes, and both forms carrying conflicting old values. All 72 JP2 and 54
  JPH edits preserved the target codestream, independently decoded samples,
  color and unrelated UUIDs. The targets included lossy and lossless
  8-, 10- and 12-bit grayscale for both formats, and 8-bit RGB JP2. One
  additional Sony-to-RGB-JPH edit preserved all 2717 × 3701 RGB samples.
  Six contradictory host requests and ten inconsistent file headers
  preserved the existing output on refusal.
- The 0.8.35 Linux external image-usability check used a JPEG metadata source
  and encoded targets for JPEG, TIFF, DNG, PNG, WebP, JP2, JPEG XL and HEIC.
  The AVIF CLI lane was skipped in that run. A separate encoded AVIF sample
  passed the primary ICC removal and decoder checks, which supports the
  bounded container operation.
  [Image-usability test](../../tests/metatransfer_image_usability_test.cmake#L682)
- The archived OpenMeta 0.5.1 qualification covers 14 encoded JP2/JPH cases,
  including 8-, 10- and 12-bit grayscale. For the 0.8.35 baseline, a JPEG
  source transferred capture metadata to one archived 64 × 64, 10-bit JPH.
  ExifTool read back the metadata and the correct precision. The codestream
  and independently decoded pixel hash matched the original JPH.
  [Boxed JP2/JPH regression tests](../../tests/jp2_rewrite_test.cc#L121)
- Historical camera and JPEG corpus comparisons establish broad reading
  evidence. Pair acceptance requires a checked destination with actual
  raster facts, eligible metadata and a decoder result.

## Pair qualification

Use real source files with known portable metadata and actual encoded targets.
Use focused synthetic fixtures for precise conflicting fields, malformed
carriers, and uncommon encodings. Run the same portable field groups across
destinations in a batch.

| Check | Required evidence |
| --- | --- |
| Capture and editorial metadata | Compare representative original date, offset, subseconds, exposure, GPS, rights, localized text, creators, and keywords with normalized readback. Record each omission, privacy removal, and representation loss. Include absent values, conflicting providers, and explicit deletions. |
| Output truth | Exercise a depth reduction, crop or resize, orientation baked into pixels, change of color space or alpha, and a compression change. Select reachable variations for each destination. Probe the encoded header or bitstream independently and compare every active alias that asserts one of those facts. |
| Color | Exercise an eligible output ICC and a mismatched source profile. Cross-check header and codestream signaling, active rendering metadata, and profile or attribute association. Include HDR and scene-linear paths in their own profiles when supported. |
| Edit preservation | Compare media payload hashes in metadata-only edits, then independently decode representative outputs. When a permitted orientation or color change changes presentation, compare media bytes and verify the intended presentation separately. Read back unmanaged metadata and unaffected references. |
| Rejection and rollback | Make host declarations disagree with encoded facts, exercise recognized unsupported graphs and carrier layouts, and verify the original file and any caller-owned output remain intact on preflight failure. |

The pair receipt records source family and selected image, source and target
hashes, destination encoding and geometry, transfer mode, OpenMeta revision,
reader and decoder versions, expected and observed metadata by family, and
the outcome of the mandatory checks. Measure portable field retention over
the eligible source fields with a legal target carrier. Track safe omissions
separately. A false target fact, invalid reference, or failed decode disqualifies
the tested profile regardless of its metadata retention score.

### Next qualification batches

1. Extend rendered qualification to more RAW camera families, source
   scopes and color profiles. Measure eligible field retention per family.
2. Broaden output validation where a consumer needs more encoded profiles.
   Distinguish container capability from direct source–destination evidence.
3. Qualify additional EXR attributes and part layouts as host writers adopt
   them. Check types, units and the selected part for each mapping.
