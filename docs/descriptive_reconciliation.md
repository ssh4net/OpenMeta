# Descriptive metadata reconciliation

## Use the selected XMP default during transfer

Set `PrepareTransferRequest::xmp_sync_descriptive_to_native` in the C++ file
or snapshot transfer options to synchronize the selected XMP default language
for `dc:title`, `dc:description`, and `dc:rights` with their native mappings.
The existing source, destination-embedded, and destination-sidecar precedence
chooses the authoritative provider. Non-default languages remain in XMP.

Title maps to IPTC ObjectName. Description maps to IPTC CaptionAbstract and
EXIF ImageDescription. Rights maps to IPTC CopyrightNotice and EXIF Copyright.
The option defaults to false. Direct store preparation treats its input as one
provider. The selected default uses ASCII case-insensitive language matching.
A winning dirty deletion propagates through the participating native mappings.
Omission and localized alternatives supply no native authority.

For existing JPEG and TIFF edits, the file and snapshot execution helpers
also synchronize mapped fields already present in the destination. The
CLI uses the same preparation path. Hosts that prepare and apply separately
can call `prepare_metadata_for_existing_target_file()` with the encoded
destination they will edit.

JPEG supports leading EXIF APP1 and a single Photoshop APP13 IPTC resource.
TIFF supports IPTC in primary IFD tag 33723 and per-tag EXIF deletion. The
edit keeps destination-only IPTC datasets and unrelated Photoshop resources.
Malformed or ambiguous IPTC, including TIFF IPTC carried in Photoshop tag
34377, stops preparation when IPTC synchronization participates. EXIF
deletion updates the active IFD. Unreferenced bytes can remain in the file.

When preparing without a destination, IPTC deletion applies to the source
datasets. Unbound JPEG preparation and other targets outside the TIFF family
require a generated EXIF replacement for EXIF deletion.

Native participation follows the target's supported carriers and the request's
EXIF/IPTC inclusion settings. Reconciliation errors stop preparation. See
[XMP synchronization policy](xmp_sync_policy.md) for the carrier selection
and projection controls.

## Digital creation timestamp reconciliation (0.8.33)

Use `reconcile_creation_timestamp()` from `openmeta/metadata_reconcile.h` for
the separate digital creation group. It reads `xmp:CreateDate`, the EXIF
`DateTimeDigitized` group, and IPTC-IIM DigitalCreationDate/Time (2:62/63).
The input is a finalized store for one logical document. The result is one
replacement store that can go through the normal snapshot and transfer APIs.

The default fails if participating families disagree. Select
`PreferSourceOrder` to use the first present family in `family_priority`
(XMP, EXIF, IPTC by default). Date precision, fraction digits and the presence
and sign of the offset are retained, including negative zero. `Z` and
`+00:00` agree. The transaction does not infer a timezone or shift a clock time.
Disable EXIF participation to reconcile partial dates or dates without time.
Disable IPTC participation to reconcile fractional seconds. A selected native
family that cannot represent the full value makes the transaction fail.

The default ignores deletions. `PropagateDirty` accepts a dirty primary-key
deletion as an explicit request to clear the group and its companions. A
missing family does not supply authority. A retained timestamp explicitly
clears absent EXIF companions on writeback. Duplicate active values, mixed
origin blocks within a native family, malformed dates, and structured XMP in
the managed property are errors. The input and output may be the same store.

## Standard descriptive values (0.8.27)

Version 0.8.27 adds experimental C++ contract 1 in
`openmeta/metadata_reconcile.h`. It resolves a bounded set of shared descriptive
fields before creation, editing, serialization and transfer. Each input store
must represent one logical document; the host partitions unrelated images and
BMFF item scopes before calling it.

## Selected fields and families

| Canonical XMP | IPTC-IIM | Optional IFD0 / TIFF-XMP alias |
| --- | --- | --- |
| `dc:title[@xml:lang=x-default]` | 2:5 ObjectName | None |
| `dc:description[@xml:lang=x-default]` | 2:120 CaptionAbstract | 0x010e / `tiff:ImageDescription` |
| `dc:creator[n]` | Repeated 2:80 Byline | 0x013b / `tiff:Artist`, one creator only |
| `dc:subject[n]` | Repeated 2:25 Keywords | None |
| `dc:rights[@xml:lang=x-default]` | 2:116 CopyrightNotice | 0x8298 / `tiff:Copyright`, scalar only |

The namespace URIs are `http://purl.org/dc/elements/1.1/` and
`http://ns.adobe.com/tiff/1.0/`. XMP always participates. Native IPTC participates
by default; set `participate_iptc=false` to exclude it. The EXIF bridge requires
`enable_exif_bridge=true`. Each field has an independent selection flag.
The bridge rejects multiple creators and two-part legacy native copyright;
it does not join or split those values. EXIF type 2 ASCII and type 129 UTF-8
follow the existing profile translator. Other EXIF fields are outside this API.

## Authority and deletion

`FailOnConflict` is the default. Different participating values fail before
publication. `PreferSourceOrder` uses the first present family in the unique
`family_priority` permutation, defaulting to XMP, IPTC, EXIF. Within XMP,
canonical DC wins over a conflicting TIFF alias under that explicit preference;
an alias supplies a missing DC value. The managed alias is synchronized too.
Creator order matters. Keywords compare as multisets, retaining repeated text.
When reconciliation updates repeated IPTC entries, it uses the block ID,
the position within that block and the entry ID, in that order. A second
block can restart its positions at one. This ordering keeps the operation
count and the edits consistent when only some values change.
Duplicate active singleton keys or duplicate XMP array indices are ambiguous,
even when their text matches.

Absence does not request deletion. The default `Ignore` policy ignores
tombstones. `PropagateDirty` accepts dirty deletion intent only when the group
has no active replacement. Multiple dirty deletions of the same XMP array
item or TIFF-XMP alias represent one request. Repeating reconciliation
does not add another deletion. Active items supersede item tombstones. Clean
tombstones are ignored before their stale payload is inspected. Non-default
language siblings and unrelated/custom XMP remain in the store.

Original XMP entry IDs and sparse array indices survive positional updates.
Excess original items become tombstones; appended items use indices above the
retained managed maximum. No compaction or arbitrary RDF merge is inferred.

## Transaction and limits

The input must be finalized. Output publication occurs after all selected
families, projections and final store validation succeed. Source/output aliasing
is supported. Failure leaves output unchanged and mutation counts zero; the
result identifies the failed stage, field, family and entry where available.
Hosts synchronize shared objects. The API introduces no mutex or atomic state.
Preparation may allocate and use multiple cold staging stores. It reuses the
existing translators in fixed batches; this is one externally visible
transaction, not an allocation-free or single-clone path.

Hard maximum defaults bound the complete source before cloning: 200,000 entries
and blocks, 64 MiB arena, and 4,096 bytes per inspected key. Selected unique
source properties are capped at 1,024, selected text at 8 MiB, aggregate
participating bytes at 16 MiB, and edit operations at 4,096. Callers can lower
these limits and the embedded validation limits. Text, participating-byte and
operation budgets include projected values and bounded scratch work; the source
property count refers to original selected entries. Reinspection does not charge
the same original source entry twice. Native IPTC field byte limits still apply
(64 title, 2,000 caption, 32 per byline, 64 per keyword, 128 rights).
Enabled EXIF projections also obey the existing profile translator text limits.

For non-ASCII IPTC text, reconciliation first checks the value's own block
for a UTF-8 declaration (dataset 1:90, ESC `%` `G`). When that block has no
marker, it may use exactly one declaration from a block with the same
`BlockInfo` format, container and ID. Invalid block references cannot supply
or inherit a declaration. Ambiguous or incompatible declarations cause
`SourceEncodingConflict`. Output is checked again after projection.

For IPTC-to-XMP translation, reconciliation copies an inherited marker
only into temporary storage, once per receiving block. Each copy costs
one operation, one scratch entry, three arena bytes and seven participating
bytes (four for the key and three for the value). The original marker and
text keep their separate origins. The standalone IPTC-to-XMP translator still requires
a declaration in the native value's own block.

```cpp
openmeta::MetadataReconcileOptions options;
options.conflict_policy =
    openmeta::MetadataReconcileConflictPolicy::PreferSourceOrder;
options.enable_exif_bridge = true;
const auto result =
    openmeta::reconcile_descriptive_metadata(store, options, &store);
if (result.status != openmeta::MetadataReconcileStatus::Ok) {
    // Existing store is unchanged. Inspect result.failed_stage and failed_field.
}
```

## Read, prepare and write

For custom containers, set `preserve_custom_xmp_structures=true` on the C++
bytes/file snapshot read options, random-access snapshot read options, file
preparation options, or prepared-snapshot execution options that read destination
XMP. The default is false. Retention mode rejects unsupported, malformed or
truncated XMP packets rather than returning a successful partial tree, including
when another packet decoded successfully. Size failures report `LimitExceeded`. If a destination packet or sidecar
selected for merge is present but unusable, preparation fails and reports
the carrier status. No partial tree enters the selected store.

Reconciliation checks the participating title, description and rights
fields and validates their native mappings. An unrelated type, count or
zero rational denominator no longer blocks a valid update. Structural and
resource limits still apply. An empty selected default or an ambiguous
native text value can still stop the update. Check the field diagnostics
before choosing a replacement or deleting a value.

Reconcile the chosen source before preparation. Destination-sidecar and embedded
XMP merge controls are separate writer policies; loading a destination sidecar
does not import a source sidecar. Under the default transfer policy, a later
destination winner can produce different XMP and native EXIF/IPTC values. Use
source precedence to keep the reconciled source's values, or enable descriptive
transfer sync for the three supported fields. XMP-only workflows
should disable native emission and generated native projection as appropriate.
Non-overlapping custom trees are retained; overlapping declared roots can fail
structural validation instead of being merged heuristically.

Carrier regression fixtures cover JPEG, BigTIFF, PNG, WebP, JP2/JPH and bounded
HEIF/AVIF/CR3 rewriting with exact media/unmanaged-byte checks. Their synthetic
payloads establish metadata preservation, not pixel validity or every BMFF
graph shape. Native IPTC readback applies to JPEG/TIFF; other tested carriers
carry the reconciled XMP and EXIF.

This API does not implement full MWG synchronization, arbitrary-schema
reconciliation, general RDF, source-sidecar discovery or ICC carrier removal.
Python does not expose this new C++ contract yet. ABI 4 remains unfrozen; rebuild
with matching 0.8.27 headers and binaries. Existing translation contracts,
prepared patch contract 2 and snapshot wire 1 are unchanged.
