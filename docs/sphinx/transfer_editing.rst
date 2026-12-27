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
conflict, preparation fails.

A private entry can still be unreadable. For example, the camera can
supply a null address for a Canon table or a Panasonic serial number.
OpenMeta keeps the entry with ``EntryFlags::Unreadable``. Do not use
the TIFF header as its value. When using the callback reader, check
``ExifRandomAccessDecodeResult::complete()`` as well as ``decode.status``.
A skipped vendor table can leave the outer EXIF readable.

Inspect ``PrepareTransferResult::message`` and the MakerNote policy decision.
OpenMeta warns about recognized references to earlier TIFF data, missing
external directories and unreadable external values in older Olympus and
Epson directories. Copying the original TIFF prefix could restore a field
that the user removed. The writer leaves that prefix out. A standalone
Kodak ``0x8290`` directory link is separate from ``0x927C``. OpenMeta
reports the omitted link instead of copying its old address.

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
