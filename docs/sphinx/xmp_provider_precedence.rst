XMP provider precedence
=======================

As of 0.8.55, the first provider that owns a top-level XMP property supplies
its complete structure, array or set of language alternatives. For example,
a history event from the destination keeps its own identifier and date.
The source cannot add an email address to a destination contact. Different
properties remain independent. Two namespaces can use the same local name.

The reader recognizes repeated packets across a PSD resource and a packet
block or matching sidecars. Portable output also recognizes complete matching
decoder blocks in a finalized store. Repetitions within a list keep their
order and multiplicity. Direct calls to ``decode_xmp_packet`` still append
entries. Validate the combined store before using it for editing.

For custom structures, enable portable existing XMP output with
``xmp_include_existing=true`` and
``xmp_existing_namespace_policy=PreserveCustom``. Use
``preserve_custom_xmp_structures=true`` when reading source files or destination
carriers through the high-level helpers. Explicit declarations support
``Struct``, ``Bag``, ``Seq`` and ``LangAlt``; see
:doc:`structured XMP editing <structured_xmp_editing>`.

Selection and deletion
----------------------

The source file or snapshot is one provider. The destination can contribute
an embedded packet and up to two sidecars. For ``photo.jpg``, OpenMeta checks
``photo.xmp`` first and ``photo.jpg.xmp`` second. Both sidecars have the same
priority relative to the source and the embedded packet. The first sidecar
wins conflicts between the two. Provenance blocks within a provider do not
partition its trees.

The identity is the root namespace URI plus its unqualified top-level name.
All children belong to that scope, including fields with another namespace URI,
nested declarations and sparse indexed items. Selected items preserve their
order and multiplicity; portable RDF output can compact sparse array positions.

An empty live container claims its root. A dirty-deleted top-level property
claims deletion; clean tombstones do not claim ownership. A selected bare scalar
can replace a later declared tree. A child-only fragment without a top-level
property cannot claim the root. Discarded declarations cannot shadow a selected
scalar or resurrect its children. Source stores and captured snapshots remain
unchanged.

The same rule applies to standard structures and arrays, including paths
that the decoder represents as indexed entries. Use the language controls
below when a lower-priority provider should fill in translations.

Merge missing custom languages (0.8.33)
---------------------------------------

Set ``PrepareTransferRequest::xmp_merge_custom_lang_alt`` to fill missing
languages in a live, explicitly declared top-level custom ``LangAlt``. This is
available in file and snapshot preparation when portable custom XMP
preservation is enabled. The selected provider keeps the root and its kind.
Other live ``LangAlt`` providers can supply missing languages in existing
provider order. Language identity is ASCII case-insensitive. A higher-priority
dirty language tombstone suppresses a lower live value, while a live value in
the same provider supersedes its older tombstone. Root deletion, mixed kinds
and nested collections retain whole-root precedence.

Merge standard DC languages (0.8.34)
------------------------------------

Set ``PrepareTransferRequest::xmp_merge_standard_lang_alt`` to merge missing
direct languages for ``dc:title``, ``dc:description`` and ``dc:rights`` across
the ordered source, destination-embedded and destination-sidecar providers.
The option defaults to ``false`` and is independent of
``xmp_merge_custom_lang_alt``; enabling either option does not enable the other.

A live language or dirty language deletion in a higher-priority provider owns
that language, using ASCII case-insensitive language identity. A live value in
the same provider supersedes its older tombstone. A higher-priority root
deletion, scalar, incompatible container or nested collection retains existing
whole-root precedence instead of becoming a partial merge.

Non-``x-default`` alternatives remain XMP-only. ``x-default`` follows existing
native projection and reconciliation policy; this option does not infer a new
default or create native EXIF/IPTC values. The C++ and Python command-line
wrappers expose ``--xmp-merge-standard-lang-alt`` and
``--xmp-merge-custom-lang-alt``. The eight Python transfer file/snapshot probe
and write functions expose matching false-by-default keyword arguments.

Validation and bounds
---------------------

Each provider's explicit graph is checked before precedence removes competing
entries. Duplicate declarations, invalid kinds, missing live parents, malformed
paths and resource-limit failures do not become valid because that provider
would lose. With ``MergeIfPresent``, an absent packet is optional. If a selected
packet exists but cannot be read or decoded, preparation stops. Inspect the
sidecar or destination embedded status before retrying.

The shared ``XmpStructureLimits`` apply to each input provider and the final
selected store. There are at most four providers. The scoped preflight shares
the existing structure core and borrows the store arena. It does not clone a
whole store for each graph check. File and sidecar decoding can use isolated
cold scratch before ordered append so decoder validation sees one provider at
a time. Preparation may allocate; package replay retains its existing contract.

Both language merge options default to false. The wire formats retain their
versions. ABI 4 remains unfrozen. Rebuild clients with matching headers and
libraries and synchronize access to shared objects in the host.

See :doc:`XMP synchronization policy <xmp_sync_policy>`,
:doc:`descriptive reconciliation <descriptive_reconciliation>`, and
:doc:`explicit ICC removal <icc_removal>`.
