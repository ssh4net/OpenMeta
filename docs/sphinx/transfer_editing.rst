Editing existing images
=======================

Use logical fields for common camera data and exact keys for custom XMP.
Logical creation and editing use contract 3. Exact typed editing remains
at contract 4. Rebuild clients with matching OpenMeta headers and binaries
within development ABI 4.

Empty transfers
---------------

When a finalized source contains no entries or target facts and there is
nothing to write, an edit preserves the validated input bytes. Existing
metadata stays in place. OpenMeta skips the empty portable XMP packet.
This rule applies to the embedded edit. It does not create a new image or
verify that a decoder can read every pixel.

* To seed a packet, set ``PrepareTransferRequest::emit_empty_xmp`` or
  ``TransferProjectionOptions.emit_empty_xmp`` in Python. Keep XMP output
  enabled. The CLI switch is ``--emit-empty-xmp``.
* Explicit sidecar writes, lossless serialization, removals, target facts,
  version requests and signing requirements follow their own policies.
  A direct XMP dump still serializes its requested packet.
* A nonempty source that loses fields during filtering or projection still
  follows the selected loss policy. Inspect the property report as described
  in :doc:`transfer_projection`.

For JPEG, PNG and WebP, a target specification can supplement donor
metadata. Dimensions and orientation alone cannot replace a camera
record when the donor has no EXIF. Use an explicit EXIF version or
profile to create one. An explicit translation of existing EXIF
geometry still works. Mapped camera attributes from EXR part zero can
supply the EXIF record on their own. The encoder supplies the image facts.

When privacy filtering removes the last camera field on a JPEG, PNG or
WebP edit, OpenMeta keeps a known destination EXIF orientation of 2 through 8.
An explicit ``target_image_spec`` orientation takes precedence. File edits
can read the destination orientation. When preparing a bundle from a
standalone store without destination bytes, supply the orientation yourself.
An unrelated donor cannot establish the display orientation of the output.

Privacy edits with a separate donor
------------------------------------

The filters cover recognized fields in the selected metadata carriers.
They do not sanitize an entire file. For example, some Samsung cameras
append ``MCCData`` after the JPEG end marker. This mobile country code can
disclose a country even after ``--omit-gps``. The editor preserves the
trailer. Check application-specific data separately before sharing.

For JPEG, PNG, WebP, HEIF, AVIF and CR3, a privacy filter stops an edit
if the donor has no EXIF and the editor would keep enabled destination
EXIF. To preserve unrelated values, read and edit the destination
metadata. To discard writable EXIF if there is no replacement, use
``--remove-missing exif``. Make the XMP decision separately. For example,
this command permits removal of both carriers when the donor cannot
replace them.

.. code-block:: console

   metatransfer --target-png --source-meta donor.jpg --omit-gps --omit-personal \
       --remove-missing exif --remove-missing xmp --output shared.png original.png

The same switches apply to JPEG, WebP, HEIF, AVIF and writable CR3
metadata items. The C++ request and Python
``TransferProjectionOptions`` expose ``remove_missing_exif`` and
``remove_missing_xmp``. See :doc:`writer_target_contract` for the
recognized PNG text keys and the separate JPEG IPTC option.

If the filter removes the last donor XMP value, the editor removes the
enabled, writable destination XMP carrier even when ``xmp_include_existing``
is off. With ``--no-xmp`` the destination packet stays in place.
``--omit-personal`` filters the IPTC Extension properties
``PersonInImage`` and ``PersonInImageWDetails``, including the names and
identifiers in their records. Review comments and other free text
separately.

Deleting an EXIF field with ``MetaEdit`` does not delete a previous
copy in XMP. For example, an XMP creator can remain after you delete
EXIF ``Artist``. For a privacy edit, enable ``omit_personal`` and keep
both carriers enabled. Supply replacement XMP to keep unrelated fields.
Use ``remove_missing_xmp`` only if you can discard the whole packet.

Updating camera CR3 files
-------------------------

The camera's EXIF records are read-only, even with explicit removal.
OpenMeta can replace a single existing XMP UUID packet if the new
packet fits. Use an XMP-only edit and include the donor's decoded XMP.
This leaves any GPS position in the camera EXIF intact. Review the
donor's XMP for camera and location fields before sharing the result.

.. code-block:: console

   metatransfer --target-cr3 --no-exif --no-icc --xmp-include-existing \
       --source-meta donor.jpg --output edited.cr3 original.cr3

An oversized, missing or duplicate reservation stops the edit. The
editor also refuses removal of the reserved packet.

Large JPEG XMP packets
----------------------

JPEG APP1 holds an ordinary portable XMP packet up to 65,502 bytes. To
write a larger packet, set ``request.jpeg_extended_xmp_max_bytes`` in C++,
``projection.jpeg_extended_xmp_max_bytes`` in Python, or pass
``metatransfer --jpeg-extended-xmp-max-bytes N``. The opt-in value caps the
complete portable XML packet and cannot exceed 67,108,864 bytes. The
writer keeps a small standard packet with a link and splits the remaining
properties into extension chunks. Sidecar output keeps the complete XML.
A failed cap or malformed destination leaves the target and output path
unchanged. The reader verifies the complete extension before exposing its
properties. For a large Python property value, pass a sufficient
``max_bytes`` to ``Entry.value()``.

Editing just the XMP
--------------------

A camera file can have usable XMP and EXIF entries that fail validation
for new output. To change only XMP, use ``extract_xmp_store`` in C++ or
``Document.xmp_only()`` in Python. This makes a detached copy of the
XMP entries without serializing them first. Full-document editing still
validates the other entries.

Use a structured read for records and arrays. A default flat read cannot
recover the difference between a bag and a sequence. The following
example adds a new custom property. It requires a destination path that
does not exist.

.. code-block:: python

   import openmeta as om

   source = "input.jpg"
   doc = om.read(source, preserve_custom_xmp_structures=True)
   xmp = doc.xmp_only()
   key = om.metadata_typed_xmp_key("urn:studio:review", "Reviewed")
   entry = om.metadata_typed_entry(key, om.metadata_typed_text("yes"))
   edited = xmp.edit_metadata_typed([om.metadata_typed_add(entry)])
   result = om.transfer_snapshot_file(
       edited.build_transfer_source_snapshot(),
       edit_target_path=source, output_path="reviewed.jpg",
       include_exif_app1=False, include_iptc_app13=False, include_icc_app2=False,
       xmp_project_exif=False, xmp_project_iptc=False,
       xmp_include_existing=True,
       xmp_existing_namespace_policy=om.XmpExistingNamespacePolicy.PreserveCustom,
   )
   if result["overall_status"] != om.TransferStatus.Ok:
       raise RuntimeError(result["error_message"])

``xmp_only()`` refuses an incomplete read. ``doc.xmp_read_complete``
also accepts a valid container with no XMP and a standalone XMP packet
without an image container. ``Entry.xmp_container_kind`` identifies
``Struct``, ``Bag``, ``Seq``, ``LangAlt`` or ``None_``. To change an
existing text leaf, use its exact schema URI and ``xmp_path`` with
``metadata_typed_set``. Use ``metadata_typed_add`` for an absent key.

The example leaves native EXIF, IPTC and ICC output disabled. It replaces
the portable packet, so inspect ``result["prepare_property_report"]``
for omissions. An edit invalidates existing C2PA credentials. The JPEG
writer removes the invalidated manifest. Configure a signing workflow
separately if a replacement credential is required.

``preserve_custom_xmp_structures=True`` is also available on
``read_bytes``, snapshot readers and transfer helpers. For a snapshot
transfer the option applies to any additional XMP providers read during
execution. Set it when reading the original snapshot as well.

Merging existing packets
------------------------

A missing ``MergeIfPresent`` provider is optional. When a selected provider
exists but cannot be read or decoded, the transfer stops before writing.
Inspect ``xmp_existing_sidecar_status`` and
``xmp_existing_destination_embedded_status``. Check the corresponding
``_loaded`` flags when you require the provider to exist. For ``photo.jpg``
the sidecar search reads ``photo.xmp`` and then ``photo.jpg.xmp``. The first
sidecar wins a conflict. The second can add other properties.

The first provider of a history, list or contact supplies the whole property.
Enable ``xmp_merge_standard_lang_alt`` to fill in missing translations for
title, description and rights. See :doc:`xmp_provider_precedence`.

JP2, JPEG XL and PSD destinations
---------------------------------

JP2 image edits use EXIF and XMP UUID boxes. Boxed JPH edits and encoder
operations keep their existing box types. A JP2 edit preserves unrelated XML,
including GML. When metadata moves local codestream fragments, the editor
updates supported top-level ``ftbl`` offsets. It refuses edits that would
leave unresolved references. See :doc:`writer_target_contract` for limits.

When filtering GPS or personal metadata, check that a selected destination
carrier can be replaced or removed. An edit fails if it would retain an
unhandled carrier that may contain the filtered data. A generic JUMBF box
can contain private information. Use ``--jumbf-policy drop`` to request
removal of these boxes. JPEG XT image layers are independent of JUMBF.
See :doc:`writer_target_contract` for the supported carriers and limits.

Regions, panoramas and auxiliary images
---------------------------------------

The example uses the default transfer policy. This excludes recognized
IPTC Extension and MWG region lists, panorama geometry, depth data, gain maps, auxiliary
image references and the source subject identifier (``rdf:about``).
The same rule applies to XMP merged from a destination or sidecar.
A missing structure declaration below an excluded root does not block
transfer of independent properties. Selected roots still require valid
structure, including regions retained for an unchanged image.
A matching width and height alone cannot establish that the pixels,
orientation or companion data are the same.

When the host knows the JPEG image, geometry, orientation and referenced
data are unchanged, set ``PrepareTransferRequest::xmp_image_data_unchanged``
or ``TransferProjectionOptions.xmp_image_data_unchanged``. This requires
compatible JPEG transfer with existing portable XMP and ``PreserveCustom``.
Read custom trees in structured mode. Personal filtering still removes
regions and the subject identifier. Standard output image facts still
follow :doc:`transfer_projection`.

A portable dump with existing XMP and ``PreserveCustom`` writes a
nonempty RDF subject as an attribute on ``rdf:Description``. Equal
subjects share one attribute per packet. A JPEG with Extended XMP
carries the same identifier in both packets. If the selected entries
identify different subjects, serialization fails before publication.
Provider precedence applies to properties and cannot resolve a
conflict about which resource the packet describes.

OpenMeta checks the available MWG applied dimensions and panorama crop
dimensions against the target JPEG frame or an explicit image size.
Recognized positive directory lengths, padding and video offsets require
enough data after the primary JPEG end marker. Supply the actual target
bytes or edit target path for those checks. OpenMeta does not decode
companion images or verify their identities. These checks cannot repair
a stale reference in the source.

Both native and Python commands accept ``--preserve-custom-xmp-structures``.
This flag controls reading. To include the existing custom fields in
portable output, use ``--portable-include-existing-xmp`` with ``metadump``
or ``--xmp-include-existing`` with ``metatransfer``. In either case select
``--xmp-existing-namespace-policy preserve_custom``.

For example, after checking the image and its auxiliary data, run

.. code-block:: console

   metatransfer --target-jpeg input.jpg --output reviewed.jpg --no-exif --no-iptc --no-icc \
       --preserve-custom-xmp-structures --xmp-include-existing \
       --xmp-existing-namespace-policy preserve_custom --xmp-image-data-unchanged \
       --jpeg-extended-xmp-max-bytes 16777216 input.jpg

The size option sets a 16 MiB limit for the complete portable packet.
Use ``--xmp-prefix studio=urn:studio:review`` to request a custom prefix.
The unchanged-image option requires the source and edit target to be
the same JPEG. It excludes input sidecars and target image overrides.
A direct portable XML dump has no image target and can retain these
trees for inspection. See :doc:`structured_xmp_editing` for the tree limits.

Camera MakerNotes in JPEG
-------------------------

When an EXIF block is rebuilt, the same MakerNote bytes can refer to
different data. Some cameras store their private values outside tag
``0x927C``. For the best available coverage, set
``ExifDecodeOptions::decode_makernote`` before reading the source.
Keep the original entries and their locations together through preparation.

With ``request.profile.makernote`` set to ``TransferPolicyAction::Keep``,
OpenMeta retains an unchanged note at its recorded TIFF offset and in
its original byte order when it has those locations. It can also place
supported external values, including Kodak and Ricoh data, and verified
Olympus and OM System child directories. If the retained positions
conflict, preparation fails. If the note can be omitted, retry with
``request.profile.makernote = TransferPolicyAction::Drop`` or the CLI
option ``--makernote-policy drop``.

The private directories ``mkifd*`` and ``mk_subifd*`` use tag numbers
that can overlap TIFF fields. Portable XMP skips those private entries.
Flat host export with MakerNotes enabled labels them with the private
directory and numeric tag. Canonical keys and lossless XMP remain available.

A private entry can still be unreadable. For example, the camera can
supply a null address for a Canon table or a Panasonic serial number.
OpenMeta keeps the entry with ``EntryFlags::Unreadable``. Do not use
the TIFF header as its value. When using the callback reader, check
``ExifRandomAccessDecodeResult::complete()`` as well as ``decode.status``.
A skipped vendor table can leave the outer EXIF readable.

For JPEG transfers with OpenMeta 0.8.49 or later, use ``--makernotes``
to decode private directories in the transfer CLI. With the C++ file
API, set ``PrepareTransferFileOptions::decode_makernote``. A read without
this option can keep an opaque note while missing its external values.

* **Olympus.** Older ``OLYMP`` notes can refer to CameraType (``0x0207``)
  and CameraID (``0x0209``) before the note. Both TIFF readers check
  the original directories, external values and JPEG thumbnail range.
  The writer reserves only the unchanged six-byte type or 32-byte ID
  whose original record and position agree. An incomplete ownership
  check leaves the earlier value out, even if the host subsequently
  deletes the other field.
* **Epson.** The end of private value ``0x020A`` can share storage with
  EXIF UserComment. An unchanged comment occupies the original range
  once. Removing or editing the comment leaves no separate copy of its
  old contents in that range. If a larger output would make a recognized
  unreadable reference readable, preparation fails with
  ``PrepareTransferCode::ExifPackFailed``. Drop the note if the application
  can discard the private fields. The original file can still fail the
  file reader's EXIF checks.
* **Kodak.** IFD0 ``0x8290`` can point to a separate DCS camera directory.
  JPEG ``Keep`` supports one unchanged four-row layout. It consists of
  four bytes (``0x0000``), an ASCII string (``0x03F1``), one LONG
  (``0x0CE6``) and two LONGs (``0x0CE7``). The writer verifies those rows
  against the decoded directory, places the values and writes a new
  pointer. An old address by itself cannot identify the rows. Other
  layouts remain in the omission report. Rendered output, either privacy
  filter and an explicit instruction to drop MakerNotes exclude the
  directory.

Inspect ``PrepareTransferResult::message`` and the MakerNote policy decision.
OpenMeta warns when it cannot preserve an earlier value, an external
directory or a recognized unreadable value. For example, some Pentax
``0x0E00`` offsets point inside the parent EXIF directory. Those bytes
can change when EXIF is repacked. The writer leaves the original
directory bytes out to avoid restoring deleted data.

``TransferLossPolicy::Exact`` checks the selected property projections.
It provides no guarantee for private offsets, vendor checksums or derived
preview fields. If those fields matter to the application, read the output
back and compare the required values. To leave the source note out of
rebuilt EXIF, set ``request.profile.makernote`` to ``TransferPolicyAction::Drop``.

Repeated TIFF and DNG edits
---------------------------

For an existing TIFF or DNG, apply the edit to the last output. OpenMeta
checks the merged directory entries, including field types, counts,
ordered payload bytes, requested removals and selected child directories.
If they already match, the output is byte-identical. This also works for
BigTIFF and both byte orders. For DNG, use ``DngTargetMode::ExistingTarget``
when editing an existing file.

Plain TIFF and BigTIFF edits preserve all destination images. A source
thumbnail cannot add a page or replace a preview. The target owns encoding
tables, palettes, GeoTIFF fields and private image data. Native TIFF metadata
can exceed JPEG's APP1 limit up to the 64 MiB TIFF payload bound.

When replacing primary XMP, OpenMeta drops page and direct SubIFD references
to the same packet. It preserves independently stored packets unless the
edit explicitly requests stripping them.

A camera replacement in plain TIFF clears old EXIF and GPS directories
when the source omits them. Use selective native edits for individual
fields. A primary IPTC update removes old IPTC from Photoshop resources.

Keep EXIF enabled when applying ``omit_gps`` or ``omit_personal`` to
TIFF and DNG. These options also remove selected fields from retained
camera records. Either option drops opaque MakerNotes and DNGPrivateData.
Check separate packets, disabled carriers and user text before publication.

A DNG containing a CFA or LinearRaw plane keeps the backing file's native
camera and lens identity. A missing native lens field stays absent. A
portable XMP packet can still describe a host-authored lens. When target
bytes are available, portable XMP also retains matching native camera
and lens fields from the source. The existing and template modes omit
foreign camera values and donor interoperability tables. An EXIF-only
reader therefore sees the original native identity. Select lens data
that describes the destination. Other fields, such as subject distance
and capture timestamps, follow their normal edit rules.

A matching plan has ``output_size == input_size``. The plan still describes
the requested tags. Apply reports zero emitted updates and a package reuses
the original source range. Keep both the input and prepared bundle unchanged
through application. Replan after any change. A plan summarizes sizes and
operations and cannot authenticate an input or a bundle.

An actual change can append metadata and redirect the root IFD. A different
prefix or a different rational representation can change the serialized
bytes even if a reader shows the same value. Existing unreachable bytes can
remain in the file. For privacy-sensitive deletion, use a separate clean
rewrite and inspect the complete output.

Choosing a namespace prefix
----------------------------

A custom property keeps its identity by URI and local name. Without a
preference the writer assigns ``omns1``, ``omns2`` and subsequent names
in URI order. The following program adds one custom property and selects
``studio`` for this output. It also prepares the logical values as XMP.
Native EXIF translation is a separate operation.

For supported nested custom paths, OpenMeta declares each namespace used by
the generated XML. A path with a prefix that has no URI mapping fails before
output. If a scalar custom path exceeds the portable writer's supported shapes,
``PreserveCustom`` also fails before output. Use the lossless sidecar path
when the original XML form must be retained exactly.

.. code-block:: cpp

   #include <openmeta/metadata_editing.h>
   #include <openmeta/metadata_transfer.h>

   #include <array>
   #include <string_view>

   int main()
   {
       using namespace openmeta;
       using Field = MetadataCreationFieldKind;
       const std::array fields {
           make_metadata_creation_text(Field::LensMake, "Studio"),
           make_metadata_creation_text(Field::LensModel, "Studio 35"),
           make_metadata_creation_urational(Field::SubjectDistance, 7, 2),
           make_metadata_creation_text(
               Field::CreateDate, "2026-12-25T11:02:03.0410+05:30")
       };
       MetadataCreationRequest creation;
       creation.fields = fields;
       MetaStore camera;
       if (create_metadata(creation, &camera).status != MetadataCreationStatus::Ok)
           return 1;

       constexpr auto uri = "urn:studio:render";
       MetadataTypedEditingOperation add;
       add.entry = { make_xmp_property_key_view(uri, "Samples"),
                     make_value_view_text("256", TextEncoding::Utf8) };
       MetaStore source;
       if (!edit_metadata_typed(camera, { &add, 1 }, &source).ok())
           return 2;

       PrepareTransferRequest request;
       request.target_format = TransferTargetFormat::Tiff;
       request.xmp_include_existing = true;
       request.xmp_existing_namespace_policy =
           XmpExistingNamespacePolicy::PreserveCustom;
       request.xmp_preferred_prefixes = { { uri, "studio" } };
       PreparedTransferBundle prepared;
       const auto result = prepare_metadata_for_target(source, request, &prepared);
       if (result.status != TransferStatus::Ok)
           return 3;
       const auto& bytes = prepared.generated_xmp_sidecar;
       if (bytes.empty())
           return 4;
       std::string_view xml(reinterpret_cast<const char*>(bytes.data()), bytes.size());
       return xml.find("<studio:Samples>256</studio:Samples>") ==
              std::string_view::npos ? 5 : 0;
   }

Supply URI and prefix pairs in ``XmpPortableOptions::preferred_prefixes``,
``XmpSidecarRequest::portable_preferred_prefixes`` or the transfer request
shown above. The options own the strings. They do not register a process-wide
mapping. In the CLI, use ``--xmp-prefix studio=urn:studio:render`` with
``--xmp-existing-namespace-policy preserve_custom``. Repeat the prefix
switch for additional namespaces.

* Supply at most 64 pairs. Use unique custom namespace URIs of at most
  4,096 bytes. Use printable, XML-safe ASCII without whitespace. Each
  prefix must be unique and at most 64 ASCII bytes long.
  Prefixes must match ``[A-Za-z_][A-Za-z0-9._-]*``. XML-reserved names,
  names starting with any case of ``xml``, and standard prefixes and
  namespace URIs are reserved.
* A preference only affects a custom namespace selected for output.
  Keep existing XMP enabled and select ``PreserveCustom``. Unused mappings
  emit no declaration and do not move fallback numbers. Fallbacks skip
  selected preferred names.
* Portable dumps reject invalid mappings with ``InvalidOptions``. Direct
  Python dumps raise ``ValueError`` for invalid names. Transfer preparation
  reports ``InvalidArgument`` with a message. Transfer preferences require
  a portable XMP target. Direct lossless sidecar dumps ignore portable
  naming options.

Logical camera fields and timestamps
-------------------------------------

Use ``LensMake`` and ``LensModel`` for the lens manufacturer and model.
New properties use the CIPA ``exifEX`` namespace. Edits also recognize
historical ``exif`` properties. A single old key keeps its namespace.
If both keys are active, resolve the ambiguity before setting a value.

``SubjectDistance`` takes a positive unsigned rational in metres.
Zero and the EXIF infinity numerator ``UINT32_MAX`` are reserved.
``DigitalSourceType`` takes the canonical IPTC URI. OpenMeta checks the
exact ``http://cv.iptc.org/newscodes/digitalsourcetype/`` base followed
by one nonempty token of unreserved URI characters, excluding ``.`` and
``..``. The caller selects a term from the
`IPTC vocabulary <https://cv.iptc.org/newscodes/digitalsourcetype/digitalCreation>`_.
OpenMeta does not check membership in the vocabulary or infer a source type.

``CreateDate``, ``DateTimeOriginal`` and ``ModifyDate`` accept ``YYYY``,
``YYYY-MM``, ``YYYY-MM-DD`` or a full ``YYYY-MM-DDTHH:MM:SS`` timestamp.
A full timestamp can include one to nine fractional digits after a point,
then an optional ``Z`` or signed ``HH:MM`` offset. Creation and editing
reject invalid calendar dates and malformed times before publishing a store.
A partial date carries only the supplied precision. Supply a complete time
when translating to an EXIF timestamp group.

.. list-table:: Mapping complete timestamps to native EXIF
   :header-rows: 1

   * - Logical field
     - Native field
     - Optional companions
   * - ``CreateDate``
     - ``DateTimeDigitized``
     - ``OffsetTimeDigitized`` and ``SubSecTimeDigitized``
   * - ``DateTimeOriginal``
     - ``DateTimeOriginal``
     - ``OffsetTimeOriginal`` and ``SubSecTimeOriginal``
   * - ``ModifyDate``
     - ``DateTime``
     - ``OffsetTime`` and ``SubSecTime``

The Python example keeps the exact fractional digits and offset. It disables
the IPTC-IIM digital creation projection because that time field cannot
store subseconds. Use the translation conflict policy in :doc:`translation`
when replacing existing native groups.

.. code-block:: python

   import openmeta as om

   field = om.MetadataCreationFieldKind
   text = om.metadata_creation_text
   doc = om.create_metadata([
       text(field.LensMake, "Studio"),
       text(field.LensModel, "Studio 35"),
       om.metadata_creation_urational(field.SubjectDistance, 7, 2),
       text(field.DigitalSourceType,
            "http://cv.iptc.org/newscodes/digitalsourcetype/digitalCreation"),
       text(field.CreateDate, "2026-12-25T11:02:03.0410+05:30"),
   ])
   uri = "urn:studio:render"
   samples = om.metadata_typed_entry(
       om.metadata_typed_xmp_key(uri, "Samples"), om.metadata_typed_text("256")
   )
   doc = doc.edit_metadata_typed([om.metadata_typed_add(samples)])
   doc = (doc.translate_creation_dates(create_date_to_iptc_digital_creation=False)
          .translate_camera_text_metadata()
          .translate_capture_rational_metadata())
   packet, result = doc.dump_xmp_portable(
       include_existing_xmp=True,
       existing_namespace_policy=om.XmpExistingNamespacePolicy.PreserveCustom,
       preferred_prefixes={uri: "studio"},
   )
   assert result.status == om.XmpDumpStatus.Ok
   assert b"<studio:Samples>256</studio:Samples>" in packet
   tags = {entry.tag: entry.value() for entry in doc if entry.tag is not None}
   assert tags[0x9012] == b"+05:30" and tags[0x9292] == b"0410"

For ``transfer_snapshot_file`` and ``transfer_snapshot_probe``, assign the
same dictionary to ``TransferProjectionOptions.xmp_preferred_prefixes``
and pass the options through ``projection=``. Both assignment and retrieval
copy the dictionary. Set ``xmp_include_existing=True`` and pass
``xmp_existing_namespace_policy=om.XmpExistingNamespacePolicy.PreserveCustom``.
