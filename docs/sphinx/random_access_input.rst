Random-Access Input
===================

OpenMeta's random-access input contract is designed for image-processing and
transcoding hosts that already own storage, scheduling, and I/O policy. It is
not tied to a particular image library or file abstraction.

Quick image information
-----------------------

For a catalog or contact sheet, include ``openmeta/image_quick_info.h``.
The experimental C++ reader accepts a regular file path or a
``RandomAccessSourceRange``. Each call returns its own values. A host can reuse
the same scratch for the next image or use separate scratch per worker.

.. code-block:: cpp

   openmeta::QuickInfoOptions options;
   options.fields = openmeta::QuickInfoFields::Dimensions
                    | openmeta::QuickInfoFields::FocalLength;
   options.mode = openmeta::QuickInfoMode::CheckHeader;
   const auto result = openmeta::read_image_quick_info(path, options);
   if (result.ok() && result.info.header_dimensions.valid()) {
       // These are stored dimensions, before orientation.
       const auto canvas = result.info.header_dimensions;
   }

``ExifOnly`` reads selected metadata for fast indexing. ``CheckHeader`` also
checks the stored size when dimensions are requested for JPEG, PNG, WebP,
PSD v1 or JP2. ``HeaderOnly`` skips EXIF and returns ``Unsupported`` where
the independent check is unavailable. A missing field leaves its bit clear
in ``info.present``. Check ``header_check`` for a mismatch or an unavailable
comparison even when the read succeeds.

``info.dimensions()`` prefers the stored canvas, then EXIF pixel dimensions,
then IFD0. Metadata dimensions can be stale or describe a RAW preview.
**Never allocate pixels from this result alone.** Query the decoder for
the selected image, output dimensions, orientation and pixel layout.
Check host limits and overflow for all size, stride and alignment calculations.
Handle decoder failure even when both dimensions match.

Positional source contract
--------------------------

The positional source primitive, top-level snapshot assembly, and structured
read diagnostics are stable in :doc:`host_adoption_profile`. Low-level
format-specific scanner, payload, and decoder APIs remain experimental.

Current scope
-------------

Version 0.4.100 added the allocation-free source primitive in
``openmeta/random_access_source.h``. Version 0.4.101 added source ranges,
caller-owned read windows, and the first decoder conversion. Version 0.4.102
added source-backed nested TIFF offset resolution. Version 0.4.103 extends the
conversion to Olympus, Panasonic, and Samsung MakerNotes. Version 0.4.104 adds
bounded Fujifilm and General Imaging MakerNote source layouts. Version 0.4.105
adds Kodak fixed-layout and outer-TIFF-relative MakerNotes. Version 0.4.106 adds
Ricoh mixed-base and vendor subdirectory decoding plus Nintendo, Casio, Minolta,
and FLIR callback parity. Version 0.4.107 adds bounded JPEG segment scanning.
Version 0.4.108 adds positional PNG/WebP chunk scanning and bounded JP2/JXL/
ISO-BMFF box and metadata-item traversal. Version 0.4.109 adds positional GIF
extension scanning, EXR header traversal, logical metadata payload extraction,
and decoded source-snapshot assembly. Version 0.4.111 adds native RAF, X3F, and
CRW/CIFF positional metadata traversal plus structured snapshot-read
diagnostics. Version 0.4.112 adds bounded RAF preview-JPEG and FujiIFD traversal
plus X3F section-JPEG traversal. Version 0.4.113 stabilizes the source primitive,
top-level snapshot assembly, and diagnostics through Host Adoption Profile v1.
It provides:

- a fixed source size and synchronous ``read_at(offset, destination)`` callback
- a non-owning descriptor for caller-owned contiguous memory
- distinct exact-read, short-read, I/O, cancellation, and source-change results
- per-operation request-count, total-byte, and single-read ceilings
- independent sticky accounting state with first-failure diagnostics
- borrowed source subranges and caller-owned read-ahead windows
- direct zero-copy views for contiguous sources

``decode_exif_tiff_random_access(...)`` now traverses classic TIFF, BigTIFF,
DNG, Panasonic RW2, and Olympus ORF headers, IFDs, pointer directories, and
validated metadata values without materializing the complete source. PrintIM,
GeoTIFF, Pentax DNG private data, and selected self-contained MakerNotes are
also decoded from caller scratch. Nikon embedded TIFF/type 1, Sony outer-TIFF
IFDs, contained Canon adjusted-base payloads, Olympus nested IFDs, Panasonic
binary tables, Samsung STMN/Type2 derived tables, Fujifilm self-relative IFDs,
General Imaging Type 2 source windows, and Kodak Type 8, Type 10, and Type 11
IFDs with vendor subtables use the same bounded source. Ricoh classic notes
retain ImageInfo, CameraInfo, FaceInfo, SerialInfo, and Theta expansion, while
Nintendo CameraInfo, Casio QVC/DCI, Minolta binary tables, and FLIR
outer-TIFF-relative values retain their contiguous behavior.

Version 0.8.30 shares Canon's existing derived-table dispatch between memory
and callback inputs, including individually fetched values outside the declared
MakerNote span. Version 0.8.31 adds at most four checked alternate locations
for FilterInfo/CustomFunctions2, consuming each declared payload through caller
scratch and I/O limits. Version 0.8.32 adds AFInfo2 discovery within the declared
MakerNote span, with at most 4,096 two-byte-aligned candidates. Cap exhaustion
reports ``LimitExceeded`` and a MakerNote residual. The scan never widens to
the whole source. Positional CMT3 decoding stays inside its extracted metadata
payload. CNCV, CMP1 and CTBO now share the memory-path interpretation. CTBO
accepts at most 64 rows and validates known target sizes/types/UUIDs with exact
box-header reads (at most 32 bytes per target), without preview or media bodies.
Opaque CCTP and conservative CR3 embedded-container enrichment remain residuals.
AFInfo2 retains signed geometry and complete focus/selection masks. Tail names
use current-decode Model evidence. Direct CMT3 uses a unique earlier CMT1 from
the same source; missing, late or duplicate CMT1 keeps the tail raw. Prior store
contents supply no Model context. AFInfo3 suppression is conservative and
independent of entry order; ambiguous Model/directory evidence keeps data raw. Standalone MRW callbacks read PRD/WBG/RIF chunks and skip
unrelated/pixel payloads. Sony SR2-private metadata uses bounded decryption
scratch; native RAF follows private TIFF F000 edges without following pixel
strip offsets. This is targeted metadata support, not universal layout parity.

Native Pentax ``AOC`` notes carried by TIFF tag ``0x927c`` resolve out-of-line
values from the containing TIFF origin; inline values retain the note's byte
order and directory position. Callback reads use that TIFF range, including
values outside the declared note, and consume each borrowed view before the
scratch is reused. The separate ``PENTAX`` header, old type 2 notes, RICOH notes
and DNG private blocks keep their existing offset rules. The native AOC rule is
the supplied maintenance contract, supported here by synthetic regressions;
this correction does not qualify an original-camera corpus.

Canon base selection excludes value candidates that overlap the current
MakerNote IFD's count, entries or next-IFD pointer. An in-range directory is
not evidence of a value table. Other signature and base-selection rules remain
in effect, including the existing deterministic fallback when two non-directory
tables remain plausible. This resolves the owned external-relative
CameraSettings fixture; it does not resolve general Canon offset ambiguity.

Canon directory extent recovery handles one extra counted row only when that
row starts with a zero next-IFD pointer and a unique preceding SHORT
CameraSettings entry points exactly to the corrected directory end. The complete
declared directory and self-sized table must fit the note, and preceding TIFF
types must be supported. Other shapes retain the existing exclusion and
fallback rules. Recovery changes interpretation only; source bytes are retained.
The callback decoder preserves its selected signed value base when using a
bounded local MakerNote slice; it does not guess a new base after rebasing.

Snapshot ``residual_reasons`` distinguishes MakerNote, raw-carrier preservation,
embedded-container enrichment, source enrichment and unclassified paths.
Projection uses producer reasons, never request intent alone. The first known
skipped MakerNote offset/tag is retained. Aggregate-only manually constructed
results produce a generic residual diagnostic.

``scan_jpeg_random_access(...)`` locates leading EXIF, XMP, ICC, MPF, vendor
APP, JUMBF, Photoshop IRB, FLIR, and comment segments through the same
positional source. It reads at most 512 bytes from a metadata segment for
classification, preserves multipart APP11 normalization, and stops at Start of
Scan without reading entropy-coded image data. Returned offsets are relative to
the supplied source range.

``scan_png_random_access(...)``, ``scan_webp_random_access(...)``,
``scan_gif_random_access(...)``,
``scan_jp2_random_access(...)``, ``scan_jxl_random_access(...)``, and
``scan_bmff_random_access(...)`` provide the same descriptor contract. PNG text
prefixes are scanned incrementally. GIF traversal reads extension framing and
sub-block lengths while skipping raster sub-block contents. JP2/JXL/BMFF
traversal reads structural boxes and metadata tables while skipping image
codestream, ``mdat``, and unrelated payload bytes. These six scanners require a
32-byte minimum window; larger windows reduce callback traffic.

``decode_exr_header_random_access(...)`` traverses EXR attributes and stops at
the header terminator without reading chunk tables or pixel data. Structural
reads use caller-owned read-window storage. The largest selected attribute value
must fit caller value scratch; ``value_scratch_needed`` reports its exact size.
``measure_exr_header_random_access(...)`` validates the structure without
fetching attribute bodies.

``extract_payload_random_access(...)`` fetches one discovered logical metadata
stream. It supports direct ranges, GIF sub-blocks, multipart JPEG ICC and
extended XMP, general multipart blocks, and bounded Deflate/Brotli
decompression through caller-owned compressed and output storage.

The JPEG snapshot reader resolves a standard packet's
``xmpNote:HasExtendedXMP`` link after scanning APP1 packets. It validates
the complete continuation sequence and packet identifier before publishing
extended properties. An absent or damaged linked packet reports a decode
failure while retaining usable main-packet properties. Caller-owned payload
scratch and random-access byte limits apply to the assembled packet.

Explicitly typed RAF, X3F, and CRW sources use native positional readers. RAF
reads its fixed header and declared native directories, X3F reads its header,
section directory, and ``PROP`` sections, and CRW follows CIFF directory
offsets and individual values. These paths do not read intervening image
payload ranges. When embedded-container decoding is requested,
``scan_raf_random_access(...)`` follows the header-declared preview JPEG and
FujiIFD/TIFF range, while ``scan_x3f_random_access(...)`` follows declared
``IMA2``/``IMAG`` ``SECi`` JPEG sections. Both stop at Start of Scan without
fetching entropy-coded image data.

Callback example
----------------

.. code-block:: cpp

   #include "openmeta/random_access_source.h"

   struct HostReader {
       // Host-owned file, range, asset, or proxy state.
   };

   openmeta::RandomAccessIoResult
   host_read_at(void* context, uint64_t offset,
                std::span<std::byte> destination) noexcept
   {
       HostReader* reader = static_cast<HostReader*>(context);
       return {/* code */, /* bytes_read */};
   }

   HostReader reader;
   openmeta::RandomAccessSource source =
       openmeta::make_callback_random_access_source(
           source_size, &reader, host_read_at, true);

   openmeta::RandomAccessReadLimits limits;
   limits.max_requests          = 4096;
   limits.max_total_bytes       = 32ULL * 1024ULL * 1024ULL;
   limits.max_single_read_bytes = 4ULL * 1024ULL * 1024ULL;

   openmeta::RandomAccessReadState state;
   std::array<std::byte, 16> header;
   openmeta::RandomAccessReadCode code =
       openmeta::random_access_read_exact(source, 0, header, &state, limits);

``random_access_read_exact(...)`` does not retry a short read. A host using a
partial-read transport must complete retries inside the callback or return the
actual shorter count. OpenMeta performs range and budget checks before invoking
the callback.

TIFF/DNG decode
---------------

.. code-block:: cpp

   std::array<std::byte, 16 * 1024> structural_window;
   std::array<std::byte, 1 * 1024 * 1024> value_scratch;

   openmeta::ExifRandomAccessScratch scratch;
   scratch.read_window = structural_window;
   scratch.value = value_scratch;
   scratch.window_options.minimum_read_bytes = structural_window.size();

   openmeta::RandomAccessSourceRange range =
       openmeta::make_random_access_source_range(
           source, tiff_offset, tiff_size);
   openmeta::MetaStore store;
   std::array<openmeta::ExifIfdRef, 128> ifds;
   openmeta::ExifRandomAccessDecodeResult result =
       openmeta::decode_exif_tiff_random_access(
           range, store, ifds, scratch,
           openmeta::ExifDecodeOptions{}, limits);

The structural window must hold at least 20 bytes for BigTIFF. Larger windows
batch adjacent reads. It must not overlap the value scratch. The value scratch
holds out-of-line metadata values or the combined GeoTIFF parameter payloads.
Nested MakerNote reads may also need space while the parent MakerNote remains
in the buffer. ``value_scratch_needed`` reports the largest total capacity
observed so far; a retry may reveal a larger requirement. OpenMeta does not
allocate a replacement.

Container scan
--------------

.. code-block:: cpp

   #include "openmeta/container_scan.h"

   std::array<std::byte, 512> scan_window;
   openmeta::ContainerRandomAccessScratch scan_scratch;
   scan_scratch.read_window = scan_window;
   scan_scratch.window_options.minimum_read_bytes = scan_window.size();

   openmeta::RandomAccessSourceRange jpeg =
       openmeta::make_random_access_source_range(
           source, jpeg_offset, jpeg_size);
   std::array<openmeta::ContainerBlockRef, 32> blocks;
   openmeta::ContainerRandomAccessScanResult scan =
       openmeta::scan_jpeg_random_access(
           jpeg, blocks, scan_scratch, limits);

   if (!scan.complete()) {
       // Inspect scan.input for source, scratch, or resource-limit failure.
   }
   if (scan.scan.status != openmeta::ScanStatus::Ok) {
       // Source I/O completed, but the JPEG is unsupported or malformed.
   }

The 512-byte window preserves bare APP1 XMP detection parity. Smaller windows
work when every required probe fits and otherwise return ``ScratchTooSmall``.
``measure_scan_jpeg_random_access(...)`` reports ``scan.needed`` without block
output storage.

PNG, WebP, GIF, JP2, JXL, and ISO-BMFF use the corresponding
``scan_*_random_access(...)`` and ``measure_scan_*_random_access(...)`` pairs.
They require at least 32 bytes of read-window storage. A 4 KiB or larger window
is generally a better host default for table-heavy BMFF files.

Bounded payload and snapshot assembly
-------------------------------------

.. code-block:: cpp

   #include "openmeta/metadata_transfer.h"

   std::array<openmeta::ContainerBlockRef, 64> blocks;
   std::array<openmeta::ExifIfdRef, 128> ifds;
   std::array<uint32_t, 64> payload_indices;
   std::array<std::byte, 4 * 1024> read_window;
   std::array<std::byte, 2 * 1024 * 1024> payload;
   std::array<std::byte, 2 * 1024 * 1024> compressed_payload;
   std::array<std::byte, 1 * 1024 * 1024> value;

   openmeta::ReadTransferSourceSnapshotRandomAccessScratch scratch;
   scratch.blocks             = blocks;
   scratch.ifds               = ifds;
   scratch.payload_indices    = payload_indices;
   scratch.read_window        = read_window;
   scratch.payload            = payload;
   scratch.compressed_payload = compressed_payload;
   scratch.value              = value;

   openmeta::ReadTransferSourceSnapshotRandomAccessResult result =
       openmeta::read_transfer_source_snapshot_random_access(
           source_range, openmeta::ContainerFormat::Jpeg,
           scratch, {}, limits);

The scanner, payload, decompression, and value workspaces are caller-owned and
valid only for the call. The returned ``TransferSourceSnapshot`` owns its
finalized ``MetaStore``, so those workspaces may be released or reused afterward.
Request-count and byte ceilings are cumulative across scan, payload, decode,
PNG text-prefix, and optional raw-carrier reads.

The high-level positional path supports JPEG, PNG, WebP, GIF, JP2, JXL,
HEIF/AVIF/CR3 BMFF containers, native TIFF/DNG-family input, EXR headers, and
native RAF, X3F, and CRW metadata. RAF/X3F embedded decoding follows declared
preview, FujiIFD, and section-JPEG ranges without searching arbitrary image
bytes. A missing declared lane that would require fallback signature hunting,
selected source-wide BMFF enrichment, unsupported MakerNote subpaths, and
whole-file raw-carrier preservation increment
``residual_metadata_paths``. The decoded snapshot remains usable, but
``complete()`` returns false.

Project machine-readable diagnostics without allocation:

.. code-block:: cpp

   std::array<openmeta::ReadTransferSourceDiagnostic, 8> diagnostics;
   openmeta::ReadTransferSourceDiagnosticsResult diagnostic_result =
       openmeta::collect_read_transfer_source_diagnostics(
           result, diagnostics);

Each record has severity, stable code, domain, format, source offset, required
byte count, item count, EXIF/native tag, and original input failure code where
available. Name and short-message helpers return static strings. If ``written``
differs from ``needed``, resize the caller buffer and project again; the
snapshot read itself is not repeated.

Raw-carrier preservation is opt-in and copies only discovered carrier bytes
within ``max_raw_carrier_bytes``. Ordinary decoded snapshot assembly does not
retain the whole source, and transfer still uses the normal safety policy and
decoded re-emission rules.

Real-time and concurrent use
----------------------------

The positional source, scanner, decoder, and payload layers add no global state,
virtual dispatch, ``std::function``, hidden allocation, file-position mutation,
locking, or background work. The high-level snapshot result intentionally owns
its ``MetaStore`` and optional raw-carrier bytes. The callback is a plain
function pointer, and all counters belong to operation-local state.

OpenMeta does not issue concurrent callbacks within one synchronous scan or
decode.
Separate operations may share an immutable source when ``concurrent_reads`` is
true and the host context supports concurrent positional reads. Each operation
must use separate decoder scratch and accounting state.

The TIFF/DNG decoder batches adjacent structural reads through caller-owned
scratch and keeps out-of-line values in separate caller storage so they do not
evict the structural cache. Pixel and media payloads are outside this metadata
contract and are not read by positional container scanning.

Source lifetime
---------------

``RandomAccessSource`` is borrowed. Backing memory, callback, and context must
remain valid and immutable for the complete operation. If a callback detects
replacement, truncation, or another size-changing mutation, it must return
``RandomAccessIoCode::SourceChanged``.

Use the memory descriptor when the host already owns the complete encoded asset.
Use the callback descriptor for file handles, range-backed storage, host asset
APIs, and I/O proxy objects.
