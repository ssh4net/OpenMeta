# Security Policy

OpenMeta treats **all file metadata as untrusted input**. Image/container files
and their metadata blocks are a common attack surface (memory corruption,
resource exhaustion, and output/log injection).

## Threat Model

Assume inputs may be maliciously crafted to:
- trigger out-of-bounds reads/writes via bad offsets/sizes/counts,
- cause integer overflows (e.g., `count * element_size`),
- create cycles/recursion in pointer structures (IFD loops),
- force unbounded allocations or decompression bombs ("zip bombs"),
- inject control sequences or confusing Unicode into console/logs/exports.

## Parsing Safety Requirements

All parsers/decoders must:
- Validate **every** offset/length against the available buffer before reading.
- Guard multiplications/additions against overflow and validate computed ranges.
- Enforce explicit resource limits (entries/blocks/value bytes) and fail "soft"
  (skip entry / mark status) rather than crashing.
- Avoid recursion; prefer iterative decoding with visited-set loop detection.
- Preserve unknown/invalid payloads losslessly as `bytes` (do not assume C-strings).

EXIF/TIFF decoding uses `ExifDecodeLimits` to cap IFD count, entry count, and
total value bytes.

## Recursion & Traversal Budgets (Recommended)

OpenMeta design rule: metadata decode must never rely on unlimited recursion or
unbounded graph walks.

Recommended limits by block family:
- EXIF/TIFF + MakerNotes (IFD pointer graph): keep
  `exif_limits.max_ifds <= 128`, `max_entries_per_ifd <= 4096`, and
  `max_total_entries <= 200000`; keep visited-offset loop checks enabled.
  The contiguous TIFF container scanner separately tracks at most 256 distinct
  IFD offsets and 256 pending offsets. Tracking exhaustion returns `Malformed`;
  cycles through recorded offsets are skipped. This scanner budget also applies
  before EXIF decoding and on measurement paths.
- XMP RDF/XML (element nesting): keep `xmp_limits.max_depth <= 128` and
  `xmp_limits.max_properties <= 200000`. A direct XMP or Photoshop IRB
  decode with `max_properties = 0` permits no XMP properties. Calling
  `normalize_resource_policy` first replaces zero with the 200,000 default.
- JUMBF/C2PA (nested BMFF + CBOR): keep `jumbf_limits.max_box_depth <= 32`,
  `max_boxes <= 65536`, `max_cbor_depth <= 64`, and
  `max_cbor_items <= 200000`. Keep `max_semantic_work` finite; zero selects
  the library's finite default rather than disabling this budget.
- BMFF metadata discovery (HEIF/AVIF/CR3/JP2/JXL): uses internal hard caps for
  nested box scans (depth-capped and box-count-capped by decoder path).
- CR3 preview UUID scan: internal hard caps
  (`depth <= 16`, `boxes <= 65536`).
- CRW/CIFF directory decode: internal hard cap (`depth <= 32`) plus EXIF entry
  budgets.

For JUMBF preflight checks, use `estimate_jumbf_structure(...)` before full
decode when you need to enforce stricter deployment-specific depth policy.
For cross-decoder policy setup, start from `recommended_resource_policy()` and
override only what your application needs.

## Read budgets

Use a maintained Expat build for XMP processing. We recommend Expat 2.7.2
or later, or a vendor build with equivalent fixes. The decoder rejects
DOCTYPE declarations and limits live parser allocations independently
of optional Expat features.

Start with `recommended_resource_policy()`. A high-level read shares its work,
decompression, and JUMBF allowances across carriers and scratch retries.

| Limit | Default |
| --- | ---: |
| Container descriptors | 65,536 |
| Parts in one assembled payload | 16,384 |
| Output per payload | 64 MiB |
| Decompressed bytes per payload | 16 MiB |
| Decompressed bytes per read | 64 MiB |
| Maximum decompressed to compressed size ratio | 1,024 |
| Charged decode work per read | 256 MiB |
| JUMBF semantic work per read | 1,048,576 units |
| CBOR key path length / total path bytes | 16 KiB / 16 MiB |

A nonzero policy-level `max_decompression_ratio` or
`max_total_decode_work_bytes` overrides its payload-level setting.
Zero on these new limits selects a bounded default. The optional
`max_file_bytes` cap remains disabled at zero. Setting
`max_output_bytes` to zero removes that individual ceiling while the
decompression limits remain active. The vector read helper bounds its
own scratch growth independently.

Standalone ICC, IPTC-IIM, Photoshop IRB and OpenEXR decoders constrain the
whole destination store, including entries already present. Their new
`max_total_entries` and `max_arena_bytes` fields default to 200,000 and
64 MiB. Zero selects those defaults. The tightest nonzero ceilings stay
with the store after the decoder returns. Use a fresh store for an
independent read. A nested TIFF can use only the remaining entry budget.
Its remaining allowance does not lower the ceiling on the parent store.
Discard partial results after a hard limit failure.

The work counter charges payload processing, multipart lookups, and EXIF
and XMP decoding. It includes native MRW metadata reads, Canon text
scoring (at most 256 bytes per candidate text per pass), and expanded
XMP attribute names even on elements that produce no properties. JUMBF
uses separate semantic and path counters. The counters are deterministic
units of work. They do not measure elapsed time
or total process memory. `max_decode_millis` is reserved. Enforce hard
deadlines and process memory limits in the host when required.

The remaining XMP work allowance also caps live Expat allocations. The
parser uses the smaller of that allowance and the larger of 8 MiB or
four times the input size. A very small allowance can prevent parser
initialization even when the entire input fits. Leave room for the parser
when choosing limits from measured work counters.

Use `simple_meta_read_growing` for bounded retries. It allows four decode
passes and never re-appends an earlier pass to the store. With caller-owned
fixed buffers, retry only `OutputTruncated`. The scan's `needed` counts
descriptors, the EXIF result's `ifds_needed` counts outer TIFF directory
slots and the payload result's `needed` counts bytes. Only the first
`ifds_written` slots contain references. Private MakerNote directories
consume `max_ifds` without adding to either output count.
`LimitExceeded` is terminal.
A scan past the hard cap reports at most 65,537 descriptors. Never use
that sentinel as an allocation request. Treat partial metadata as incomplete.
For example, an EXIF limit can stop a read before a later XMP packet is
visited. An empty XMP result in this case cannot establish that the file
has no XMP.

EXIF limits on one part do not end the read. The decoder skips a directory
with more than `max_entries_per_ifd` entries, or a MakerNote or PrintIM table
that is too large, and continues with the next part. The status is then not
`LimitExceeded`. `limit_reason`, `limit_ifd_offset` and `limit_tag` describe the
first skipped part, `metaread` prints them as `exif_limit`, and validation adds
the warning `exif/part_skipped`. An ordinary entry whose value is longer than
`max_value_bytes` stays in the store without the value, marked `Truncated`.
An oversized first directory in the outer TIFF ends the read. An oversized
first directory inside a private MakerNote TIFF skips only that note.
The limits on directory count, total entries, arena bytes and decode work
apply to the whole read.

With MakerNote decoding enabled, OpenMeta expands only the first eligible
MakerNote in each EXIF directory. It keeps subsequent original tags subject
to the same store limits. This avoids repeated expansion when several tags
refer to one directory. Derived fields found only in later notes are omitted.

For HEIF reads, provide at least 256 KiB of available thread stack plus
space for caller frames, callbacks and any instrumentation. The regression
test exercises a small HEIF image on a 256 KiB thread. Measure the full
call chain for the host's compiler, build options and enabled features.

## Store Edits and File Inputs

`commit` retains inherited store ceilings. A failed entry insertion or arena
copy rolls back the whole edit batch and returns the original snapshot with
`resource_limit_exceeded()` set. Callers must check that flag before publishing
the result. Logical editing and translation transactions reject failed commit
candidates before assigning output. Healthy empty edits retain their no-op
behavior. A failed edit arena cannot be used as a source for a successful commit.

`ByteArena` rejects out-of-range spans with subtraction-based bounds checks on
both 32-bit and 64-bit targets. Allocation alignment must be a nonzero power of
two; invalid alignment returns an empty span and sets the arena failure flag.

`MappedFile` accepts regular files, including symlinks to regular files. It
checks the opened descriptor/handle type. POSIX opens are nonblocking so a FIFO
cannot block before type validation. Type checks do not sandbox filesystem paths;
hosts remain responsible for path authorization and directory trust.

For XMP sidecars the tools, validator and Python reader check regular file
type and apply the smaller of the file cap and the XMP packet cap. An
unset packet cap selects 64 MiB for sidecars. Decode work is shared
with the image and all its sidecars. `MappedFile::open_with_size` reports
the observed byte count on the same handle even when a limit rejects it.

Keep mapped files stable while parsing. Another process can invalidate a
mapping by truncating its backing file. For incoming uploads or mutable
inputs, finish reading the bytes into owned memory before parsing. In Python
use `openmeta.read_bytes` with an explicit input cap.

Built-in output writers stage files exclusively in the destination directory.
On Linux, publication to an empty path tries a no-replace rename where
available and falls back to a hard link if unsupported. If neither method
works, the write fails without exposing an incomplete file.
Existing links and non-regular targets are refused on replacement. On POSIX
an overwrite preserves the owner's user ID, group ID and ordinary permission
bits or fails before publication. Set-ID bits are omitted. A file replacement
does not promise to preserve extended attributes or ACLs. Use a trusted
destination directory and serialize competing changes to the same path.
Windows library paths accept UTF-8. For legacy narrow names that are not UTF-8
the native code page is used.

TIFF and GPS edits clear superseded value ranges when the writer can prove
they are unused. Shared, opaque and unrelated data can retain copies. See
[the TIFF output contract](docs/writer_target_contract.md#tiff-and-dng)
before distributing files with sensitive content.

## Output & Export Safety Requirements

Tools and exporters must never emit raw metadata bytes without sanitization.

Safe/unsafe contract:
- `safe` paths are default. They must not silently fall back to raw bytes.
  If text is malformed/unsafe, return an explicit status/issue and keep output
  sanitized.
- `unsafe_...` paths are explicit opt-in for raw bytes/words. They still must
  enforce memory/path/resource safety checks.

Console (`metaread`) rules:
- Print **ASCII-only** output. Non-ASCII and control bytes must be escaped
  (e.g. `\\x1B`, `\\xE2\\x80\\xAE`) to prevent terminal injection and display spoofing.
- Apply strict size limits for printing (`--max-bytes`, `--max-elements`,
  `--max-cell-chars`). File-size caps (`--max-file-bytes`) are optional overrides;
  parser/decode budgets are the primary protection.
- If sanitization or truncation is triggered, annotate with a structured
  placeholder (for example `<CORRUPTED_TEXT:unsafe_console_text:...>`) so users
  don't mistake it for authoritative text.

Structured exports (JSON/XML/XMP/etc.) rules:
- Escape per-format (JSON string escaping; XML entity escaping) and never embed
  untrusted text into markup/attributes without escaping.
- Prefer explicit encodings for binary fields (hex/base64) instead of "best effort" text.
- Preserve provenance: mark values that were lossy-sanitized or truncated.
- Validation should expose machine-readable issue codes (for example
  `xmp/output_truncated`, `xmp/invalid_or_malformed_xml_text`) for gating and
  allowlist workflows.

## Testing & Fuzzing (Required)

Before merging changes that touch parsing, decoding, or exports:
- Build and run unit tests (`OPENMETA_BUILD_TESTS=ON`) with sanitizers when possible.
- Run libFuzzer targets (`OPENMETA_BUILD_FUZZERS=ON`) under ASan/UBSan for a
  reasonable time budget and keep corpus/regressions.
- Run FuzzTest targets (`OPENMETA_BUILD_FUZZTEST=ON`) when enabled in your environment.

Unit tests require GoogleTest to be discoverable via `find_package(GTest CONFIG)`
or `CMAKE_PREFIX_PATH`.

Some optional release/interop tests can launch external tools such as ExifTool
to validate files produced by OpenMeta. Treat those tools as part of your test
environment, not as OpenMeta runtime dependencies. On macOS, use a patched
ExifTool version when running validations against untrusted files; older
ExifTool releases have had macOS metadata-write command-injection issues in
their own tooling.

Example workflow (Linux/Clang):
```bash
cmake -S . -B build-tests -G Ninja -DCMAKE_BUILD_TYPE=Debug -DOPENMETA_BUILD_TESTS=ON
cmake --build build-tests
ctest --test-dir build-tests --output-on-failure

cmake -S . -B build-fuzz -G Ninja -DCMAKE_BUILD_TYPE=Debug -DOPENMETA_BUILD_FUZZERS=ON
cmake --build build-fuzz
./build-fuzz/openmeta_fuzz_exif_tiff_decode -max_total_time=60
```

## Reporting Vulnerabilities

If you find a security issue, please use GitHub private vulnerability
reporting:

- https://github.com/ssh4net/OpenMeta/security/advisories/new

Please provide a minimal reproducer file (or hex snippet), build flags, and
stack trace. Avoid publishing exploit details until a fix is available.
