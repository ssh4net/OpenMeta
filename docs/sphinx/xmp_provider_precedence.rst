Complete custom XMP provider precedence
=======================================

Version 0.8.29 extends transfer precedence to explicitly declared custom XMP
roots. The first provider with an active or dirty-deleted top-level property
owns that whole root. Nested fields, arrays and language alternatives travel
with the selected root. A later provider cannot add children or change its
container kind. Separate roots remain independent, including the same local
name under a different namespace URI.

This applies when portable existing custom XMP output is selected:
``xmp_include_existing=true`` and
``xmp_existing_namespace_policy=PreserveCustom``. Use
``preserve_custom_xmp_structures=true`` when reading source files or destination
carriers through the high-level helpers. Explicit declarations support
``Struct``, ``Bag``, ``Seq`` and ``LangAlt``; see
:doc:`structured XMP editing <structured_xmp_editing>`.

Selection and deletion
----------------------

A source snapshot or file is one logical provider. An optional destination
embedded packet and an optional destination sidecar are separate providers.
Existing source/embedded/sidecar precedence options determine their order.
Provenance blocks inside a provider do not partition its trees.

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

This policy selects complete declared custom roots. It does not combine fields
from competing versions of a root or define general RDF/MWG synchronization.
Standard namespaces retain their existing rules, including the complete DC
creator/subject selection added in 0.8.28.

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
would lose. Optional carrier decode failures retain their existing status and
rollback behavior; a failed optional packet contributes no partial tree.

The shared ``XmpStructureLimits`` apply to each input provider and the final
selected store. There are at most three providers. The scoped preflight shares
the existing structure core and borrows the store arena. It does not clone a
whole store for each graph check. File and sidecar decoding can use isolated
cold scratch before ordered append so decoder validation sees one provider at
a time. Preparation may allocate; package replay retains its existing contract.

The opt-in merges add C++ preparation options. Their defaults preserve existing
behavior: whole-root selection for declared custom roots and the pre-0.8.34
per-property path for standard DC alternatives. Wire-format versions are
unchanged. ABI 4 remains unfrozen. Hosts synchronize shared objects and use
matching headers and binaries.

See :doc:`XMP synchronization policy <xmp_sync_policy>`,
:doc:`descriptive reconciliation <descriptive_reconciliation>`, and
:doc:`explicit ICC removal <icc_removal>`.
