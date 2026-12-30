# Canonical Metadata Serialization

## Primary ICC removal and collection precedence (0.8.28)

Explicit C++ primary ICC removal now reaches JPEG and TIFF/DNG edits and exact
packages. Omission and last-tag deletion preserve their prior behavior. Request
and bundle layouts grow within unfrozen ABI 4; match headers and binaries.
See [the removal contract](icc_removal.md). DC creator/subject carrier merges
select complete collections while retaining mixed provenance within one source.


## ICC authoring and serialization (0.8.25)

ICC authoring/editing contracts 2 and canonical ICC serialization contract 1
support fresh host-provided header/tag data, transactional exact-key changes,
checked measure/write, deterministic layout and existing ICC carrier paths.
Profile IDs clear by default; dirty deletion intent is retained before transfer
filtering. Clean transfer compatibility remains, with corrected fixed-point
illuminant encoding. ABI 4 and existing layouts are retained. Full RDF authoring
remains open; ICC class/tag/color semantics stay host-owned.
See [ICC lifecycle contract](icc_authoring.md) for shapes, limits and compatibility.

## Prepared native IPTC patching (0.8.24)

Prepared patch contract 2 adds native IPTC-IIM beside EXIF and scalar XMP in one
transactional plan. Select an active dataset occurrence and exact native shape;
the canonical serializer records value offsets by source entry ID. Fixed-width
updates preserve dataset ordering, duplicate identity and short/extended headers.
Text, bytes and well-formed arrays are copied raw; no implicit transcoding,
terminator insertion or numeric endian conversion occurs. Source whole-store
validation remains independent of raw IPTC update semantics.

Preparation and worker creation may allocate. Patch success/failure, payload
views and replay remain allocation-free, with stable payload addresses and sizes.
Every family is preflighted before any write; alias checks cover all payloads.
Replay preserves EXIF then XMP order and appends IPTC. Hosts own synchronization,
framing and publication. The native IIM limits are explicit in `options.iptc`;
new widths or fields require preparing a new plan. No Python patch binding is
added. See [canonical_patching.md](canonical_patching.md) for the full contract.

Version 0.8.24 retains unfrozen ABI 4 and appends IIM options/status to public
patch structures. Rebuild consumers with matching headers and binaries. Source
snapshot v1, IIM serializer contract 1, signer packages and Host Adoption Profile
v1 are unchanged. No atomics, mutexes or automatic cross-family synchronization
were added. Full RDF authoring remains open; bounded ICC construction is covered by 0.8.25 above.

## Edited-snapshot C2PA signing (0.8.23)

`prepare_c2pa_signing_context()` combines an edited `TransferSourceSnapshot`
with the exact target bytes for JPEG, boxed JPEG XL, HEIF, AVIF and CR3. The
owned `PreparedTransferC2paSigningContext` retains the prepared metadata,
external-signer handoff and complete rewritten asset stream without C2PA.
Metadata preparation and content-binding results remain separate. In particular,
C2PA-only input can return `Unsupported/RequestedMetadataNotSerializable` for
metadata preparation and `Ok` for binding; check both results.

Pass the handoff to the host's manifest builder and signer, then use
`execute_prepared_c2pa_signing_context()` with the signer material and target
bytes. Validation replans the target and compares the complete binding stream
before staging or publishing output. A changed scan/codestream byte or prepared
metadata value fails. Changes confined to bytes removed or replaced by the
rewrite can pass when the complete binding stream and request semantics match.
The executor uses that fresh plan. JPEG signing contexts require complete marker
framing, bounded segment/SOS headers and an EOI marker; trailing bytes are
retained. This structural check does not decode or validate image pixels.
Contexts and source snapshots remain unchanged.
The host provides signature creation, certificate trust and cryptographic
verification; OpenMeta checks the existing structural signer contract.

`C2paSigningContextLimits` defaults to 200,000 snapshot entries and 64 MiB of
snapshot arena data. These two limits must be nonzero. `max_binding_bytes=0`
allows any binding size; set a nonzero limit to bound its materialization.
`OpenMetaResourcePolicy::max_file_bytes` independently caps target input bytes.
The decoded-store ceilings exclude separately owned raw carriers; bound
optional raw-carrier ingestion with the snapshot read/serialization limits.
These preparation, validation and execution operations allocate. Hosts must
synchronize access to shared mutable objects. Preflight failures publish no
context or output bytes; a byte writer's I/O failure retains the existing
partial-write behavior.

Python exposes `prepare_c2pa_signing_context(snapshot, target_bytes, ...)`,
returning independent `prepare_status`, `binding` and `overall_status` fields.
Set `jumbf_policy=TransferPolicyAction.Drop` to omit projected JUMBF
when requesting C2PA-only output. The returned `C2paSigningContext` provides `request()`, `validate(target_bytes)`
and `execute(target_bytes, ..., apply=True)`. Pass immutable Python `bytes` for
the target. Raw handoff/binding bytes require `unsafe_handoff_bytes()` and
`unsafe_binding_bytes()`; output asset bytes require `unsafe_execute()`.
These accessors export the retained stream and handoff issued at preparation;
they do not inspect another target. If the target changes before signing, call
`validate(current_target_bytes)` before exporting. Execution always validates
the supplied target again. The safe executor reports results without exposing
asset bytes. Python accepts
`policy`, `max_snapshot_entries`, `max_snapshot_arena_bytes` and
`max_binding_bytes` with the C++ defaults.

ABI remains 4; rebuild with matching 0.8.23 headers and binaries. Existing public
layouts, source snapshot v1 and external-signer package wire formats are unchanged.
Older preparation entrypoints remain available; use this explicit context API
when the source is an edited snapshot and signing requires target bytes.

## IPTC carrier removal (0.8.20)

Prepared bundles carry `remove_existing_iptc` for edits. With native IPTC
output enabled, deleting every dataset requests removal. Charset and version
records also count. JPEG edits additionally remove an enabled carrier when
privacy filtering eliminates its last field. See the [JPEG edit
contract](writer_target_contract.md#jpeg) for EXIF, XMP and ICC behavior.

JPEG edits remove managed IPTC resources from Photoshop APP13 streams,
preserving unrelated resources byte for byte. TIFF/BigTIFF/DNG edits remove IFD0
tag 33723 and preserve other tags and pixel data. This does not erase every
possible embedded copy. Removal conflicts with a prepared IPTC payload. Fresh
emission and payload-only handoffs reject the edit-only intent; exact-output
packages and complete C2PA binding requests carry the edited bytes. The explicit
0.8.23 signing-context API supports edited snapshots plus target bytes; the
older snapshot preparation entrypoint alone cannot establish that binding.
Snapshot wire v1 is unchanged.

The bundle layout changes within unfrozen ABI 4. Rebuild consumers with matching
0.8.20 headers and binaries. Preparation may allocate; hosts synchronize shared
objects. General transfer and existing handoff wire versions remain unchanged.

## IPTC-IIM (0.8.15)

`openmeta/iptc_iim_serialize.h` adds `serialize_iptc_iim()` for native IPTC
datasets created, edited, translated or decoded into a finalized `MetaStore`.
It emits an unwrapped IIM stream. JPEG APP13/Photoshop framing and TIFF tag 33723
remain separate; transfer dataset rebuilds use the same wire engine.

```cpp
#include "openmeta/iptc_iim_serialize.h"
#include <vector>

const auto measured = openmeta::serialize_iptc_iim(store, {});
if (measured.status == openmeta::IptcIimSerializeStatus::OutputTruncated) {
    std::vector<std::byte> bytes(static_cast<size_t>(measured.needed));
    const auto written = openmeta::serialize_iptc_iim(store, bytes);
    // Check written.ok() before handing bytes to the container writer.
}
```

The v1 contract selects active IPTC datasets only. Other families and tombstones
are ignored. It preserves duplicate keys and values, putting CodedCharacterSet
(1:90) first, then sorting by `origin.order_in_block`, record, dataset, and original
entry order for ties. Lengths through 32,767 use the two-byte form; larger values
use `0x8004` followed by a four-byte big-endian length.

Bytes, Text and well-formed Array values supply **raw payload bytes**. Arrays
receive no numeric encoding or byte-order conversion. Text hints do not transcode
bytes or insert a charset marker. Unknown binary datasets and empty payloads are
retained. Use `translate_xmp_iptc_metadata()` for its supported text mappings and
UTF-8 marker policy. This serializer checks wire structure, not IIM field-level
semantics, standard field lengths, text validity or charset consistency.

The strict API rejects out-of-range keys, scalar/empty values, malformed spans or
counts, and selected Truncated/Unreadable entries. `failed_entry` identifies a
selected entry when applicable. Default ceilings are 200,000 datasets, 8 MiB per
dataset and 64 MiB output. Limits must be nonzero; output is capped at `UINT32_MAX`
and the platform's addressable size. Complete preflight precedes payload allocation
and publication. Measurement allocates no payload or ordering scratch. Writing may
allocate bounded scratch and a complete temporary payload; system allocation
failure is not a recoverable status.

A short output span receives a deterministic prefix and returns `OutputTruncated`.
All other errors leave output unchanged with zero `written` and `needed`.
Output must not overlap the store's arena; detected overlap returns
`InvalidOptions`. Callers keep the store immutable during the call and synchronize
mutations. This is a preparation API, not allocation-free prepared patching.

JPEG/TIFF transfer retains its best-effort policy: unsupported or damaged datasets
are skipped with a warning; resource-limit failure rejects the complete rebuild.
An unchanged opaque Photoshop IPTC carrier still takes precedence when no native
IPTC dataset is dirty. That carrier pass-through is outside canonical dataset
validation. Existing public layouts and development ABI 4 remain unchanged;
consumers using the new symbols need matching 0.8.15 headers and binaries.

### JPEG IPTC replacement (0.8.16)

When a nonempty `jpeg:app13-iptc` replacement is requested, JPEG edit planning,
buffered apply and package construction validate complete Photoshop `8BIM`
resource streams. The replacement must contain at least one `0x0404` IPTC
resource and no other resource IDs. Malformed streams return `Malformed`;
mixed or IPTC-free replacement streams return `Unsupported`.

All old `0x0404` records in leading Photoshop APP13 segments are removed.
Every other record retains its exact signature, ID, name, data and padding,
including duplicate IDs and nonzero padding. Each mixed source segment yields
one residual APP13 at its original position; replacement segments are inserted
once at the first replaced marker. Resources from different sources and the
replacement are never merged, keeping each payload within 65,533 bytes.
Photoshop segments without IPTC remain byte-identical. Without an IPTC update,
APP13 resource parsing is bypassed and existing opaque bytes remain unchanged.
Post-SOS data stays opaque. This does not update semantic dependencies such as
Photoshop IPTC digest resources; preserved records are not recertified.

Mixed resources or extra old IPTC segments require `MetadataRewrite`.
`InPlace` remains available for matching IPTC-only segment counts and payload
sizes. Plan sizes and counters are rechecked before output allocation. Plans
remain summaries, not source identity bindings: keep the input and bundle
immutable between planning and execution. Apply/package failures leave caller
outputs unchanged; writer preflight errors make no writes. Sink failures can
still leave partial external output. Host code synchronizes shared objects.

`emitted_segments` and rewrite `appended_segments` count replacement plus
residual output segments. `replaced_segments`, `removed_existing_segments`
and apply `skipped` count original marker segments replaced, even when their
non-IPTC resources survive in a residual segment.

C2PA rewrite binding includes each residual through
`PreservedJpegPhotoshopResources`: `source_offset` identifies its original APP13
marker, `size` includes the emitted four-byte marker header, `block_index` is
`UINT32_MAX`, and `jpeg_marker_code` is `0xED`. It counts as a prepared segment.
Handoff/signed packages use wire version 2 only when this kind is present;
legacy kinds retain version 1. Readers reject unknown kinds and the new kind
in version 1. Binding equality applies to the prepared rewrite options; changing
edit options such as XMP stripping after preparing a signing request is outside
that binding contract. This adds no cryptographic signer or prepared IPTC patch API.

### First C2PA signing request

An explicit `TransferPolicyAction::Rewrite` can request a first signature
when the donor has no manifest. For separate files, use
`prepare_metadata_for_existing_target_file` with the actual image bytes
or `prepare_c2pa_signing_context` with the matching target. The prepared
properties come from the donor. All file ranges and the planned edit
belong to the destination. `metatransfer --dump-c2pa-binding` follows
the same rule. That stream excludes the manifest. It is not a signed
asset and does not describe a reserved slot.

### Reserve the final image for an external signer

Finish all image and metadata edits first. For a first signature on
an unsigned image, include `openmeta/c2pa_embedding.h`. The reservation
owns the exact bytes for the signer, including a placeholder and all
container lengths and offsets. The old rewrite stream above omits the
carrier and cannot supply the exclusion offsets.

```cpp
openmeta::PreparedC2paEmbedding slot;
auto r = openmeta::reserve_c2pa_manifest(
    image, openmeta::TransferTargetFormat::Jpeg, sdk_placeholder, &slot);
if (!r.ok()) return r;

// Host operation. Pass the complete stream and the returned byte ranges.
// A BMFF-aware signer takes the stream without DataHash byte ranges.
const auto manifest = sign_with_host_sdk(
    slot.image(), slot.binding(), slot.data_hash_exclusions());
return openmeta::embed_c2pa_manifest(slot, manifest, &output);
```

The host supplies `sign_with_host_sdk`. It owns signing keys, credentials,
the content digest and verification. The placeholder overload uses the
logical size of a manifest store or the matching SDK envelope. A second
overload takes the logical byte count including the outer `jumb` header.
The reserved image can differ from a signer's original placeholder bytes.
Always hash `slot.image()`. Keep the reservation alive until completion.

| Image | Reserved carrier | Signer input |
|---|---|---|
| JPEG | One or more contiguous APP11 segments | Exclude the complete segment sequence |
| PNG | One `caBX` chunk after IHDR | Exclude the length, type, data and CRC |
| WebP | A trailing `C2PA` chunk | Exclude the header and data. Include any RIFF pad byte in the hash |
| Boxed JPEG XL | A `jumb` box before image data | Exclude the box |
| TIFF, BigTIFF and DNG | Tag `0xCD41` in a new final IFD | Exclude only the fixed-size value. The tag count and offsets are final |
| HEIF and AVIF | A C2PA UUID manifest box after `ftyp` | Use the signer's BMFF hash operation on the complete asset |

The default limits are 1 GiB for the finished image and 64 MiB for the
logical store. The minimum reservation is 46 bytes. The logical store
cannot exceed 64 MiB, even if the caller raises the limit. The JUMBF
decoder also applies its structure, key, value and work limits.
Reservation rejects existing credentials, indexed MPF JPEGs, raw JPEG XL
codestreams, CR3 and layouts whose offsets cannot be preserved. Use a
supported unsigned output as the starting point.

Embedding accepts a single native manifest with a linked claim, binding
assertion and detached COSE signature. For a data hash the claim must
reference the reservation's exact exclusion. BMFF requires a referenced
BMFF hash assertion with a UUID exclusion. OpenMeta checks structure
and placement. The caller must verify the digest, signature and trust
chain on the resulting file. A shorter manifest fills the outer box
with a `skip` child or up to seven zero bytes. A failed operation leaves
the output unchanged. Synchronize access to mutable outputs in the host.

The command-line modes create new files. Both print a JSON object with
`manifest_bytes`, `binding`, `carrier` and `data_hash_exclusions`.
Offsets are zero-based. Each size is a byte count. For example, reserve
a JPEG using a placeholder from the signer, sign `reserved.jpg` externally
with the reported exclusions, then supply the returned bytes.

```sh
metatransfer --c2pa-reserve jpeg edited.jpg --placeholder slot.bin -o reserved.jpg
metatransfer --c2pa-embed jpeg edited.jpg --placeholder slot.bin \
  --prepared reserved.jpg --manifest signed.bin -o final.jpg
```

Use `--bytes 65536` in both commands to request a known logical capacity.
The second command rebuilds the same reservation from the original
unsigned image and checks the prepared file byte for byte. Neither mode
edits metadata or contacts a signing service.

## EXIF/TIFF

`openmeta/exif_tiff_serialize.h` exposes the same deterministic EXIF/TIFF
serializer used by target transfer preparation without requiring a fake target
container.

## Measure And Write

```cpp
#include "openmeta/exif_tiff_serialize.h"

#include <cstddef>
#include <vector>

const openmeta::ExifTiffSerializeResult measured =
    openmeta::serialize_exif_tiff(store, {});
if (measured.status !=
    openmeta::ExifTiffSerializeStatus::OutputTruncated) {
    // No EXIF data, invalid metadata, or a resource failure.
}

std::vector<std::byte> bytes(static_cast<size_t>(measured.needed));
const openmeta::ExifTiffSerializeResult written =
    openmeta::serialize_exif_tiff(store, bytes);
```

The output is an unwrapped little-endian TIFF byte stream beginning with `II`
and TIFF magic `42`. It contains neither an `Exif\0\0` preamble nor container
framing. `needed` supports exact capacity planning; a short span receives a
deterministic prefix and returns `OutputTruncated`.

Repeated calls against an immutable finalized store are deterministic and
safe to run concurrently. Serialization is a preparation operation and may
allocate internally. For a realtime or repeated-image path, serialize once,
retain the immutable bytes, and replay that caller-owned buffer without any
OpenMeta allocation. Per-frame fields should stay in a host-owned fixed header
unless they must also appear in EXIF/XMP.

## Carrier Wrapping

The canonical payload maps to current transfer carriers as follows:

| Destination | Prepared EXIF payload |
| --- | --- |
| JPEG and current TIFF/DNG backend handoff | `Exif\0\0` + TIFF |
| PNG `eXIf` and WebP `EXIF` | TIFF |
| JP2/JXL/BMFF EXIF carrier | big-endian offset `6` + `Exif\0\0` + TIFF |

`prepare_metadata_for_target()` now applies these wrappers to the canonical
payload. Hosts writing a different container should own its framing and use
the canonical bytes directly.

For fixed-width values that must change during repeated execution,
[`metadata_patch.h`](../src/include/openmeta/metadata_patch.h) compiles exact
key occurrences into opaque plan-scoped handles. Its immutable canonical plan,
per-worker instances, transactional typed patches, and payload replay remain
independent of container selection. See
[`canonical_patching.md`](canonical_patching.md). Do not retain or infer private
TIFF byte offsets.

## Policy And Limits

The serializer validates finalized stores by default, honors compatible TIFF
wire-type hints, and applies a caller-specified output limit. Opaque MakerNotes
are dropped by default. `PreserveOpaque` retains only an existing raw MakerNote
value; it does not reconstruct decoded vendor tables, relocate vendor-private
offsets, or repair checksums.

Indexed pages and SubIFDs use numeric order. Gaps in the indices consume no
directory space. The writer builds links to the emitted directories. It
skips misplaced directory pointers and the unmaterialized Kodak DCS IFD
instead of copying source byte positions. The skipped count excludes values
that were written but do not have an editable timestamp slot.

`include_subifds` and `inject_minimal_dng_version` are explicit because they are
RAW/DNG-oriented choices. A syntactically valid payload can still contain
image-dependent metadata that is wrong for the destination. Build and validate
against the actual encoded image specification before persistence.
