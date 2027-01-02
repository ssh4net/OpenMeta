# XMP Sync And Writeback Policy

## Shared descriptive reconciliation (0.8.27)

The new C++ reconciliation contract 1 resolves five shared DC/IPTC fields and
an opt-in three-field EXIF bridge in one externally visible transaction.
Custom-XMP retention now reaches high-level snapshot and file helpers through
an explicit flag. Host authority, deletion, resource limits and destination
XMP precedence remain explicit. Use matching headers/binaries within unfrozen
ABI 4. See [descriptive reconciliation](descriptive_reconciliation.md).

For the combined capture audit, shared-target composition and the 0.5.5
portable round-trip fixes, see [Capture synchronization milestone](capture_sync_milestone.md).

This page defines the bounded public policy for generated portable XMP during
metadata transfer.

It covers:
- generated EXIF-to-XMP properties
- generated IPTC-to-XMP properties
- source embedded XMP decoded from the source metadata
- destination embedded XMP loaded from the target file
- destination sidecar XMP loaded from a sibling `.xmp`

This is not a full arbitrary metadata synchronization engine. It is the
writer-side contract used by the transfer helpers so hosts can predict
preserve, merge, and writeback behavior.

For target-specific embedded carrier replacement and unmanaged-data
preservation rules, see
[writer_target_contract.md](writer_target_contract.md).

## Default Contract

The default transfer behavior is conservative:

| Option | Default | Effect |
| --- | --- | --- |
| `PrepareTransferRequest::xmp_project_exif` | `true` | Generate portable XMP properties from EXIF/TIFF/GPS fields. |
| `PrepareTransferRequest::xmp_project_iptc` | `true` | Generate portable XMP properties from IPTC-IIM fields. |
| `PrepareTransferRequest::xmp_include_existing` | `true` | Include existing XMP already decoded into the source `MetaStore`. |
| `PrepareTransferRequest::xmp_conflict_policy` | `CurrentBehavior` | Emit generated EXIF properties, then existing XMP, then generated IPTC properties. |
| `xmp_existing_sidecar_mode` | `Ignore` | Do not merge a destination sidecar unless explicitly requested. |
| `xmp_existing_destination_embedded_mode` | `Ignore` | Do not merge destination embedded XMP unless explicitly requested. |
| `xmp_writeback_mode` | `EmbeddedOnly` | Keep generated XMP in the managed embedded carrier. |
| `xmp_destination_embedded_mode` | `PreserveExisting` | Preserve existing embedded XMP when sidecar-only writeback suppresses generated embedded XMP. |
| `xmp_destination_sidecar_mode` | `PreserveExisting` | Preserve an existing sibling `.xmp` when embedded-only writeback is used. |

Starting in 0.8.55, the first provider of an array, structure or language
alternative supplies the whole property. This keeps each history record and
contact together, even if it uses flattened paths. The chosen collection
retains repeated values and item order. A dirty root deletion blocks fallback.
An empty declared container also claims its root.

Enable `xmp_merge_standard_lang_alt` to accept missing translations for
`dc:title`, `dc:description` and `dc:rights` from lower-priority providers.
Enable `xmp_merge_custom_lang_alt` separately for explicit custom alternatives.
With either option, a higher-priority language deletion blocks that language.
A root deletion, incompatible shape or nested collection keeps whole-property
precedence. Both options default to false.

See [provider selection and validation](xmp_provider_precedence.md).

Native EXIF and IPTC carrier emission is independent from XMP projection.
Turning off `xmp_project_exif` or `xmp_project_iptc` suppresses only the
generated XMP projection, not native EXIF/IPTC transfer.

## Existing XMP Carrier Precedence

OpenMeta first builds one decoded transfer store. Optional destination XMP
carriers are merged into that store before or after the source entries
according to explicit precedence options.

For duplicate existing XMP properties, earlier merged entries win during
portable XMP output.

| Conflict | Option | Default order | Alternate order |
| --- | --- | --- | --- |
| destination sidecar vs source embedded XMP | `xmp_existing_sidecar_precedence` | sidecar before source (`SidecarWins`) | source before sidecar (`SourceWins`) |
| destination embedded XMP vs source embedded XMP | `xmp_existing_destination_embedded_precedence` | destination before source (`DestinationWins`) | source before destination (`SourceWins`) |
| destination sidecar vs destination embedded XMP | `xmp_existing_destination_carrier_precedence` | sidecar before embedded (`SidecarWins`) | embedded before sidecar (`EmbeddedWins`) |

Use `xmp_existing_sidecar_mode = MergeIfPresent` to load both `photo.xmp`
and `photo.jpg.xmp` for `photo.jpg` in that order. Use
`xmp_existing_destination_embedded_mode = MergeIfPresent` for embedded XMP.
Both modes allow absent inputs. An existing selected packet that cannot be
read or decoded stops preparation before output. The default `Ignore` skips
that provider.

If both destination sidecar and destination embedded XMP are merged on the
same side of the source entries, `xmp_existing_destination_carrier_precedence`
decides which destination carrier wins. If they are placed on opposite sides
of the source entries, the two source-precedence options define the effective
order.

Failed or missing optional destination carriers do not silently change the
source metadata. The result reports a status and message for the attempted
sidecar or destination-embedded load.

## Generated EXIF/IPTC Versus Existing XMP

After the transfer store is assembled, `xmp_conflict_policy` decides the
relative precedence between generated portable XMP and the existing XMP set.
The existing XMP set includes source embedded XMP plus any destination XMP
carriers that were explicitly merged.

| Policy | Pass order | Practical effect |
| --- | --- | --- |
| `CurrentBehavior` | EXIF-derived, existing XMP, IPTC-derived | EXIF projection wins over existing XMP; existing XMP wins over IPTC projection. |
| `ExistingWins` | existing XMP, EXIF-derived, IPTC-derived | Existing XMP wins over generated EXIF/IPTC projection. |
| `GeneratedWins` | EXIF-derived, IPTC-derived, existing XMP | Generated EXIF/IPTC projection wins over existing XMP. |

When generated EXIF and generated IPTC projection both claim the same portable
property, EXIF-derived output is emitted first and wins. With the
`Standard` profile, an EXIF camera date can claim its native property
and XMP alias only after it passes format and calendar checks. A valid
stored timestamp survives an invalid EXIF date under all three policies.

For Standard output, `IFD0:DateTime` can use `ExifIFD:OffsetTime` and
`ExifIFD:SubSecTime` from the same authored block or its linked EXIF
directory. The TIFF readers follow one scalar IFD0 EXIF pointer. They
keep separate origin blocks and record the link even when the caller
omits pointer tags. A duplicate pointer or a second TIFF payload cannot
supply that link. Standard output keeps `exif:DateTimeDigitized`
separate from the independently authored `xmp:CreateDate`.

With `CurrentBehavior` and existing XMP enabled, both portable profiles
retain the fractional seconds and zone of an existing `xmp:CreateDate` or
`xmp:ModifyDate` when the generated EXIF date agrees through the whole
second. EXIF fractions and offsets take precedence. Conflicting or invalid
values cannot supply missing precision. The comparison uses the local
clock fields and performs no time-zone conversion. An explicit
`GeneratedWins` request uses the generated date alone.

`xmp_existing_standard_namespace_policy` applies inside the existing-XMP pass:
- `PreserveAll` keeps existing standard portable namespace entries subject to
  the conflict order above.
- `CanonicalizeManaged` drops OpenMeta-managed standard portable properties
  from existing XMP when a generated replacement exists.

`xmp_existing_namespace_policy` controls breadth:
- `KnownPortableOnly` keeps only standard portable namespaces known to
  OpenMeta.
- `PreserveCustom` also includes supported custom properties and
  [declared structures](structured_xmp_editing.md).

`PreserveCustom` is strict. If a selected custom path cannot be represented,
portable serialization returns `InvalidMetadata` before writing any bytes.
This protects callers from replacing a packet with a partial copy. To export
only standard properties, select `KnownPortableOnly` explicitly. For example,
a valid `dc:format` can still be exported under that policy when a custom
path in the same store is invalid.

The XML and XMLNS namespace URIs are reserved. Both policies exclude
them as top-level property schemas. In selected structures, `xml:`,
`xmlns:`, `rdf:` and `x:` cannot name data fields. Such paths fail before
output. The writer still uses XML and RDF syntax for language selectors,
arrays and resources.

## Paired IPTC Creation Dates

Portable IPTC projection composes these record-2 dataset pairs before applying
the conflict policy:

| IPTC-IIM datasets | Portable XMP property |
| --- | --- |
| `DateCreated` (2:55) plus optional `TimeCreated` (2:60) | `photoshop:DateCreated` |
| `DigitalCreationDate` (2:62) plus optional `DigitalCreationTime` (2:63) | `xmp:CreateDate` |

Dates must use the IPTC `YYYYMMDD` form and pass Gregorian calendar validation.
Times must use `HHMMSS` with an optional `+HHMM` or `-HHMM` offset. OpenMeta
normalizes accepted values to XMP date/date-time syntax, including a colon in
the UTC offset.

The first valid non-deleted date and time occurrence in each pair is used. A
valid date emits as date-only when its time companion is absent or malformed.
A time without a valid date emits nothing. Existing-XMP conflict behavior is
the same as for other generated IPTC properties. `CanonicalizeManaged` removes
an existing managed date only when strict composition produced a valid
replacement.

## Writeback Modes

Writeback mode controls where the generated XMP packet goes after transfer
execution.

| Mode | Edited file | Sibling `.xmp` | Cleanup behavior |
| --- | --- | --- | --- |
| `EmbeddedOnly` | Generated XMP stays in the managed embedded carrier. | No generated sidecar output. | Existing sidecar is preserved unless `xmp_destination_sidecar_mode == StripExisting`. |
| `SidecarOnly` | Generated embedded XMP blocks are suppressed. | Generated XMP is returned as sidecar output. | Existing embedded XMP is preserved unless `xmp_destination_embedded_mode == StripExisting`. |
| `EmbeddedAndSidecar` | Generated XMP stays in the managed embedded carrier. | The same generated XMP is returned as sidecar output. | No destination sidecar cleanup is requested. |

Destination sidecar cleanup is supported only for embedded writeback. If
`xmp_destination_sidecar_mode == StripExisting`, OpenMeta returns a cleanup
request for the sibling `.xmp`; `persist_prepared_transfer_file_result(...)`
performs the removal when `remove_destination_xmp_sidecar` is true.

Destination embedded-XMP stripping is supported for sidecar-only writeback on
the current managed writer targets: JPEG, TIFF/DNG, PNG, WebP, JP2, JXL, and
bounded BMFF targets (`HEIF`, `AVIF`, `CR3`). Other combinations report an
unsupported policy result instead of guessing.

Sidecar output and cleanup paths are derived from `xmp_sidecar_base_path` when
provided, otherwise from the edit/output target path. Hosts that do not have a
filesystem path can set `xmp_existing_destination_sidecar_state` explicitly so
OpenMeta can return deterministic cleanup guidance without probing the
filesystem.

The persistence helper writes generated sidecars only when sidecar output is
requested. It does not overwrite an existing sidecar unless
`overwrite_xmp_sidecar` is true.

## Non-Goals

This bounded policy intentionally does not claim:
- full MWG-style EXIF/IPTC/XMP reconciliation
- arbitrary XMP graph editing
- raw packet passthrough or byte-for-byte XMP preservation
- semantic conflict resolution beyond the documented portable property order
- full sidecar and embedded synchronization for every possible namespace

Those remain broader parity work. The current contract is meant to be stable
enough for predictable transfer and export workflows.
