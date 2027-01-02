Camera metadata for rendered images
===================================

Choose a representation for each destination. The default EXR mode
produces flat text for existing host writers. Portable XMP defaults to
the compatibility spellings. Both choices are independent of the
per-property report. Rebuild consumers with matching headers and binaries
within development ABI 4. The report fields and the exact-output policy
on this page require OpenMeta 0.8.44 or later.

Choosing the input scan
-----------------------

Byte and file snapshot reads (``ReadTransferSourceSnapshotOptions`` and
``ReadTransferSourceSnapshotFileOptions``) and file preparation
(``PrepareTransferFileOptions``) enable ``decode_embedded_containers`` by
default. The positional reader (``ReadTransferSourceSnapshotRandomAccessOptions``)
and ``ExifDecodeOptions`` default to disabled.

Leave the option enabled to find metadata embedded inside another block.
For a large TIFF, the additional XMP search can scan a large part of the
input even if the file has no embedded packet. When the required fields
are all in the outer directories, set the option to ``false`` to skip that
search. This can omit embedded metadata. It does not make a whole-file
read positional. For limited I/O, use the positional reader and check
its completion and residual counts.

Typed EXR attributes
--------------------

Use ``TransferExrMode::Standard`` for typed camera and native EXR
attributes. ``StandardWithText`` also sends unclaimed entries through the
existing flat text mapping. Some entries have no text representation.
Inspect ``property_report`` before passing the batch to the EXR writer.

The combined batch can hold 4,096 attributes. Typed values take priority.
A text property with an invalid name or encoding, or one that exceeds
the remaining capacity, does not discard valid values. Inspect omissions
or choose ``TransferLossPolicy::Strict`` to refuse an incomplete result.
The direct EXR adapter rejects empty names, names longer than 255 bytes,
embedded NULs and control characters. Clear ``fail_on_unencodable`` to
skip them and inspect the skipped count.

.. code-block:: cpp

   #include <openmeta/exr_adapter.h>
   #include <openmeta/metadata_authoring.h>
   #include <openmeta/metadata_transfer.h>
   #include <array>

   int main()
   {
       using namespace openmeta;
       const std::array fields {
           MetadataAuthoringEntry {make_exif_tag_key_view("exififd", 0x829D),
                                   make_value_view_urational(28, 10)},
           MetadataAuthoringEntry {make_exr_attribute_key_view(1, "samples"),
                                   make_value_view_i32(64)}
       };
       MetaStore source;
       if (!create_metadata_store(fields, &source).ok())
           return 1;
       PrepareTransferRequest request;
       request.target_format = TransferTargetFormat::Exr;
       request.exr_mode = TransferExrMode::Standard;
       request.loss_policy = TransferLossPolicy::Strict;
       PreparedTransferBundle bundle;
       auto prepared = prepare_metadata_for_target(source, request, &bundle);
       if (prepared.status != TransferStatus::Ok)
           return 2;
       ExrAdapterBatch batch;
       auto built = build_prepared_exr_attribute_batch(bundle, &batch);
       if (built.status != ExrAdapterStatus::Ok || batch.attributes.size() != 2)
           return 3;
       return batch.attributes[0].name == "aperture"
               && batch.attributes[0].type_name == "float"
               && batch.attributes[1].part_index == 1 ? 0 : 4;
   }

Projected fields go to ``exr_target_part`` (zero by default). Native keys
keep their original part. Each part has its own attribute names. The
host checks that those parts exist and owns header layout and pixel data.
The prepared path accepts up to 4,096 typed attributes. Attribute names
use at most 255 UTF-8 bytes. Author text, signed 32-bit integers, finite
32- or 64-bit floats and signed rationals with positive denominators.
Structural names such as ``channels`` and ``dataWindow`` are reserved.
Use the direct adapter for its wider native type support.

.. list-table::
   :header-rows: 1
   :widths: 31 30 39

   * - Capture field
     - EXR attribute
     - Meaning
   * - FNumber, ExposureTime
     - ``aperture``, ``expTime``
     - Positive floats, f-number and seconds
   * - PhotographicSensitivity and matching ISO speed fields
     - ``isoSpeed``
     - A known speed representable as a float
   * - FocalLength
     - ``nominalFocalLength``
     - Millimetres. Set ``exr_focal_length_is_pinhole`` only for a known
       pinhole focal length to emit ``pinholeFocalLength`` instead.
   * - SubjectDistance
     - ``focus``
     - Metres, only when the host sets ``exr_subject_distance_is_focus``
   * - LensMake, LensModel
     - ``lensMake``, ``lensModel``
     - Text
   * - DateTimeOriginal, OffsetTimeOriginal
     - ``capDate``, ``utcOffset``
     - Whole-second local time and seconds to add to obtain UTC.
       An EXIF offset of ``+09:00`` becomes ``-32400``.

An EXR float cannot represent every integer above 16,777,216. An inexact
ISO speed is reported as unrepresentable. A sensitivity type that specifies
only standard output sensitivity or recommended exposure index produces no
``isoSpeed``. The text fallback can still carry the declared fields.

Use an explicit owner field for ownership. A copyright notice alone
does not identify the owner. See :doc:`exr_metadata_contract` for the
reverse mappings and part selection.

.. code-block:: python

   import openmeta as om
   import struct

   key = om.metadata_typed_exr_key(2, "aperture")
   f = om.metadata_typed_float(om.MetaElementType.F32, 2.8)
   doc = om.create_metadata_store([om.metadata_typed_entry(key, f)])
   options = om.TransferProjectionOptions()
   options.exr_mode = om.TransferExrMode.Standard
   options.loss_policy = om.TransferLossPolicy.Strict
   result = doc.prepare_exr_attributes(options, include_values=True)
   assert result["prepare_status"] == om.TransferStatus.Ok
   attribute, = result["exr_attribute_batch"]
   assert attribute["part_index"] == 2
   assert attribute["value"] == struct.pack("<f", 2.8)

Python returns owned little-endian payload bytes when requested.
Otherwise ``value`` is ``None``. File helpers including
``openmeta.python.get_exr_attribute_batch`` accept ``projection=options``.
The C++ CLI accepts ``--target-exr --exr-mode standard --exr-part 2``.

Portable XMP
------------

Select ``XmpPortableProfile::Standard`` in ``XmpPortableOptions::profile``,
``XmpSidecarRequest::portable_profile`` or
``PrepareTransferRequest::xmp_portable_profile``. Both transfer CLIs
accept ``--xmp-profile standard``. The profile applies to portable output.
Alias reads and the compatibility option remain available.

.. code-block:: python

   import openmeta as om

   key = om.metadata_typed_exif_key("exififd", 0x8827)
   iso = om.metadata_typed_integer(om.MetaElementType.U16, 100)
   doc = om.create_metadata_store([om.metadata_typed_entry(key, iso)])
   packet, result = doc.dump_xmp_portable(profile=om.XmpPortableProfile.Standard)
   assert result.status == om.XmpDumpStatus.Ok
   assert b"<exifEX:PhotographicSensitivity>100<" in packet

The standard profile emits numeric ``exif:ColorSpace`` and uses
``exif:PixelXDimension``, ``exif:PixelYDimension``, ``tiff:ImageLength``,
``exif:ExposureBiasValue`` and ``exif:FocalLengthIn35mmFilm``. Native
and existing aliases compete for the same output property.
When re-exporting compatibility packets, the standard profile converts
the known ColorSpace labels to their numeric codes. It maps scalar
``exif:ISO`` and scalar ``exif:ISOSpeedRatings`` to
``exifEX:PhotographicSensitivity`` only for integers from 1 to 65535.
An ordered ``exif:ISOSpeedRatings`` array keeps its array structure.
The writer reports an invalid or out-of-range scalar without guessing
the sensitivity measure.

For generated Standard XMP, TIFF ``Software`` supplies ``xmp:CreatorTool``.
The writer does not also generate ``tiff:Software`` or ``tiff:DateTime``.
The three local times use their corresponding EXIF companions.

.. list-table::
   :header-rows: 1

   * - EXIF date
     - Companion tags
     - XMP destination
   * - DateTime
     - SubSecTime, OffsetTime
     - ``xmp:ModifyDate``
   * - DateTimeOriginal
     - SubSecTimeOriginal, OffsetTimeOriginal
     - ``exif:DateTimeOriginal``
   * - DateTimeDigitized
     - SubSecTimeDigitized, OffsetTimeDigitized
     - ``exif:DateTimeDigitized``

An independently authored ``xmp:CreateDate`` remains separate. The
Compatibility profile retains its older aliases. These generated
mappings follow `CIPA DC-010-2026, Tables 5 and 12
<https://www.cipa.jp/std/documents/download_e.html?CIPA_DC-010-2026=>`_.

For example, a fraction of ``0042`` and an offset of ``+09:00`` produce
``2026-12-25T11:00:00.0042+09:00``. A missing zone remains unspecified.
The writer joins companions only within a known source block. When it
reads a compatibility packet, the base time must agree with the XMP
alias before it can supply a fraction or offset for that alias. A
different date edited by the host keeps its own time. Standalone
companions that cannot be joined appear in the transfer omission report.

Standard writes rational properties as ``numerator/denominator``, including
``/1``. An input pair can be reduced. Compare rational values numerically.
The profile covers selected camera properties. It makes no general claim
of full XMP or EXIF specification conformance.

.. note::

   OpenImageIO 3.2.1.3 and 3.2.3.0 read ``SubjectDistance`` of ``13/2``
   as 13 in tested JPEG and TIFF files with matching native EXIF and XMP.
   Both read 6.5 from PNG and from native-only controls. ExifTool 12.76
   read 6.5 from both carriers. If you ship either OpenImageIO version,
   consider setting ``xmp_project_exif`` to ``false`` for fresh output and
   check your reader. Existing XMP can still supply that property.

Fresh EXIF
----------

Set ``exif_requirements.version`` to 300 or 310 for a rendered EXIF
carrier. The version-only option requests the four bytes ``0300`` or
``0310``. Conflicting source versions fail. To assemble and validate
a fresh JPEG or uncompressed TIFF profile also select the profile and
supply the encoder facts. A zero-initialized request leaves assembly off.

To carry EXIF 2.32, leave the version and profile requests unset and
author tag ``0x9000`` as four bytes. A request for version 232 is
unsupported. Text and a fifth terminating byte are invalid for this tag.

.. code-block:: cpp

   constexpr std::string_view version = "0232";
   const openmeta::MetadataAuthoringEntry entry {
       openmeta::make_exif_tag_key_view("exififd", 0x9000U),
       openmeta::make_value_view_bytes(std::as_bytes(std::span(version)))
   };

To project a newly authored fractional ``xmp:CreateDate`` into native
EXIF, call ``translate_xmp_creation_dates`` on the created store. Set
``MetadataDateTranslationOptions::create_date_to_iptc_digital_creation``
to ``false``. The translation can then supply ``DateTimeDigitized``,
``SubSecTimeDigitized`` and ``OffsetTimeDigitized``. The simultaneous
IPTC mapping returns ``UnsupportedPrecision`` for fractional seconds.
Check the translation status before preparing the translated store.

The next example requests fresh JPEG EXIF 3.00.

.. code-block:: python

   import openmeta as om

   spec = om.TransferTargetImageSpec()
   spec.has_dimensions, spec.width, spec.height = True, 640, 480
   spec.has_samples_per_pixel, spec.samples_per_pixel = True, 3
   spec.bits_per_sample = [8]
   spec.has_exif_color_space, spec.exif_color_space = True, 1
   options = om.TransferProjectionOptions()
   options.xmp_portable_profile = om.XmpPortableProfile.Standard
   facts = options.exif_requirements
   facts.profile = om.MetadataTargetProfile.ExifJpeg
   facts.version = 300
   facts.ycbcr_positioning = 1

Supply ``target_image_spec=spec`` and ``projection=options`` to
``transfer_snapshot_file`` with the actual target. The example assumes
a three-component YCbCr JPEG, centred chroma and sRGB. JPEG assembly
sets ComponentsConfiguration, YCbCrPositioning, the EXIF pixel dimensions
and ColorSpace. The JPEG frame retains authority over sample layout.
For uncompressed RGB TIFF, select ``ExifTiffRgbChunky`` and supply the
actual bits per sample, compression, photometric interpretation and
applicable planar layout. This profile uses ``ImageWidth`` and ``ImageLength``.
``ExifJpeg`` uses ``PixelXDimension`` and ``PixelYDimension``. Supplying
dimensions without a profile can generate both pairs. YCbCr TIFF also needs
positioning and subsampling of ``(2, 1)`` or ``(2, 2)``.
See :doc:`target_profile_validation` for the exact rule subset.

Use a positive rational for a known FNumber. Omit an unknown aperture.
Author PhotographicSensitivity (0x8827) as SHORT. To express ISO speed
100000 supply SHORT 65535, SensitivityType (0x8830) SHORT 3 and ISOSpeed
(0x8833) LONG 100000. A lone 65535 cannot establish the exact speed.
Decoding old files remains separate from validation of fresh output.

When preparing EXIF or portable XMP, OpenMeta 0.8.50 can correct two
legacy TIFF types in a copy of the source. PhotographicSensitivity
stored as LONG becomes SHORT if its value is 1 through 65534. A signed
FNumber becomes an unsigned rational if both components are positive.
The numerator and denominator stay unchanged. The source must contain
one complete, unedited scalar with a matching TIFF type and count.
OpenMeta does not select a value from a pair, infer extended sensitivity
or change the source store. This conversion excludes native OpenEXR
output and requests that include lossless XMP.

Omission reports and strict preparation
---------------------------------------

Read ``PrepareTransferResult::property_report`` or the Python
``prepare_property_report`` dictionary. ``omitted`` counts source and
route pairs. ``affected_entries`` counts distinct source entries.
``retained_elsewhere`` identifies omissions with a successful contribution
on another selected route. For example, a private EXIF tag can survive
in EXIF and have no portable XMP mapping. A duplicate with an equivalent
value can be represented once. The report compares stored XMP camera dates
with the timestamp written to the packet, including fractions and offsets.
It skips the primary links to the EXIF, GPS, SubIFD and interoperability
directories and the MPF index records (``mpf0`` tags ``0xB000`` to ``0xB004``).
Private directory links and MPF view attributes can still produce omissions.
An interoperability pointer (0xA005) belongs in ExifIFD. A pointer with
that tag in IFD0 remains an unmapped source value. See the
:doc:`writer_target_contract` for the malformed index case.

The Nikon reader can expose a primary or thumbnail TIFF field a second
time under ``mk_nikon_preview_0``. The report counts the original field
once if both entries are unique, unchanged and match in source block,
row, wire type, count and value. The original field still follows its
normal transfer policy. A private preview record, an edited alias or a
value without a matching owner can still produce an omission. A positive
Nikon type 3 layout audit checks the bounds of a declared preview. It
cannot establish that the image decodes or that all private links work.

``target_image`` counts the subset of ``filtered`` omissions that concern
the output image. These include dimensions, sample layout, orientation
and EXIF color space. They also include selected custom XMP declarations
and leaves that describe a specific image, such as the RDF subject,
regions and depth directories. See :doc:`transfer_editing` for the
unchanged JPEG option.
``target_image`` as a reason means the selected output lacks the supplied
field. ``target_override``
means the encoder supplied a different value. A matching generated field
on that route counts as represented. Set ``target_image_spec`` from the
output encoder and check it against the actual target.
The native CLI reads JPEG dimensions from the target frame. It also
checks the target EXIF orientation and color space. Supply
``--target-width`` and ``--target-height`` explicitly when comparing the
two CLIs and make sure their orientation and color space agree.

With ``transfer_snapshot_file`` in Python, pass the same facts through
``target_image_spec``. When these facts come from inspecting the JPEG,
set ``TransferProjectionOptions.jpeg_inferred_target_facts`` to true.
This lets them supplement donor EXIF. Leave it false for explicit
values from the output encoder.

``reindexed`` counts explicit flat XMP array items whose positions changed.
They count toward ``affected_entries`` and stay out of ``omitted``.
For example, a single ``dc:creator[3]`` becomes ``dc:creator[1]``. The
writer keeps the value and adds no empty creators. The detail includes
the original ``key`` and the new ``output_key``.

Each detail gives a source entry ID, a bounded display key, a route and
a reason. Values stay out of diagnostics. Display keys can contain custom
names. Treat keys as untrusted when logging. ``max_omission_details``
defaults to 64 and accepts 0 through 4096. Totals remain available after
``truncated`` becomes true.

* ``Report`` is the default. Inspect warnings and the report before use.
* ``Preserve`` requires each selected value to survive on at least one
  selected route. For example, a UserComment retained in EXIF can have
  no portable XMP representation. The report still lists the XMP omission.
  If EXIF output is disabled and XMP drops the comment, preparation fails
  with ``PropertyLoss``. Explicit filters, target image changes and array
  reindexing remain allowed.
* ``Strict`` rejects unplanned omissions, including a loss on one selected
  route when another retained the value. The preparation code is
  ``PropertyLoss`` and no partial bundle or edited output is published.
  Explicit policy filtering is counted separately and is allowed.
  For example, a selected ``xmpMM:DerivedFrom`` text value cannot replace
  its required structured reference. The report marks it ``invalid``
  and ``Strict`` refuses that loss.
* ``Exact`` applies ``Strict`` and also refuses the target image omissions,
  overrides and flat array changes above. An exact request can still
  apply explicit privacy filters. It does not require identical packet
  bytes or a particular serialization of rational values.
* ``Ignore`` skips reporting without changing which values can be emitted.

Set ``request.loss_policy = TransferLossPolicy::Preserve`` in C++ or
``options.loss_policy = om.TransferLossPolicy.Preserve`` in Python.
Both transfer CLIs accept ``--loss-policy preserve``. The other choices
are ``report``, ``strict``, ``exact`` and ``ignore``. Detail limits never relax
a refusal. If no properties are projected, automatic portable output
leaves an existing destination packet alone. Use ``emit_empty_xmp`` for
a deliberate empty packet. Explicit removals and privacy edits retain
their own replacement rules.

For BMP and Netpbm sidecars, the native CLI prints the omission reason,
key and retention status even when the loss policy refuses the write.
A free-text IIM contact has no automatic XMP equivalent. Use
``--loss-policy preserve`` if losing that field is unacceptable.

Disabling XMP output with ``include_xmp_app1 = false`` or ``--no-xmp``
also disables the IPTC fallback packet. If IPTC and its projection are
requested on a target without a native IPTC carrier, the report lists
those datasets as ``unrepresentable``. ``Preserve``, ``Strict`` and ``Exact``
refuse the loss. Set ``xmp_project_iptc`` to false to exclude this projection
deliberately. Native IPTC remains available on targets that support it.

The CLI options ``--loss-policy strict`` and ``--max-omission-details 0``
reject unplanned omissions and keep only the totals. Omit the second
option to see which fields failed.

How OpenMeta checks retained values
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The report covers selected EXIF, IPTC-IIM, portable XMP and EXR output
after privacy filtering. It includes the primary image facts withheld
by the output policy. It excludes fields generated solely by the host,
disabled routes and file offsets.

A copied Photoshop IPTC resource counts as a retained route for decoded
datasets only when the complete sequence matches. This includes record
and dataset numbers, order, repeated values, character set declarations
and binary data. The comparison allows trailing zero padding. A partial
match earns no credit. A copied resource can satisfy ``Preserve`` even
when ``Strict`` rejects a missing XMP mapping for a binary dataset.

For portable XMP, a matching caption in ``x-default`` can represent an
IPTC caption. A translation in another language cannot replace it.
OpenMeta compares repeated creators and keywords in output order and
counts each emitted item at most once. Raw non-ASCII IPTC text requires
a valid UTF-8 declaration in its own IIM block and a valid field value.

To include the source packet in this comparison, use
``xmp_include_existing=True`` with ``om.transfer_snapshot_file``. The
Python function defaults to ``False``. The C++ ``PrepareTransferRequest``
defaults to ``xmp_include_existing = true``. Set the same option in both
applications when comparing their results.

OpenMeta compares camera fields with their serialized XMP values. For
example, a complete set of five EXIF Flash children can match the bits
of the written Flash code. With the default conflict policy, an existing
``exif:DateTimeOriginal`` or ``exif:DateTimeDigitized`` can supply an offset
or a fraction when the local second agrees with EXIF. A different second,
a conflicting companion field or disagreeing XMP values prevent this
merge. ``GeneratedWins`` selects the generated value instead.

From 0.8.50, matching fractional seconds can differ in trailing zeros.
For example, matching ``.045`` and ``.045000`` retain the six digits under
the default policy. The report distinguishes a missing fraction from a
measured zero. It recognizes ``Z`` and ``+00:00`` as the same offset.

OpenMeta compares a decimal exposure value such as ``0.008`` with
``1/125`` using exact arithmetic. A rounded approximation or a string
with display units still differs. The same comparison applies to
aperture and signed exposure fields in the EXIF namespace. ExifVersion
and FlashpixVersion accept four matching digits separated by dots.
For LensSpecification, the four indexed XMP items must belong to one
packet and match the EXIF array in order. A duplicate, missing position
or mixed packet prevents a match. An unknown aperture (``0/0``) can
match only the same marker in position three or four.

The compatible EXIF writer keeps the full bytes and ASCII type of
camera Make and Model when only NUL bytes follow a printable ASCII
name. Portable XMP uses the name without the padding. Nonzero bytes
after the terminator prevent this interpretation. A usable existing
XMP value can still supply the property.

When writing little-endian EXIF from a big-endian source, a Unicode
UserComment with a byte order mark carries its own byte order. Without
that mark, the EXIF version selects the text encoding. Missing version
information selects the legacy interpretation. Duplicate or invalid
version data prevents this conversion. ASCII and opaque comments keep
their original bytes.

For structured EXIF, OpenMeta checks field types, dimensions and payload
sizes in the declared byte order. For example, it does not reverse CFA
pattern dimensions just because that would make the element count fit.

If ``Preserve``, ``Strict`` or ``Exact`` returns ``PropertyLoss``, inspect
``PrepareTransferResult::message``. From 0.8.49, a sampled omission can
identify a malformed CFA pattern, OECF table, spatial frequency response
or device setting. Version 0.8.50 adds UserComment, LearningOptOutIn,
FNumber, sensitivity and the misplaced interoperability pointer. For
example, ``[exif user-comment 0x9286 duplicate]`` identifies multiple
live entries. ``[exif f-number 0x829d wrong-count]`` means the field
does not have the single value required for output.

The extra diagnostic includes one tag and a reason.
It excludes field contents. It uses the existing detail budget and checks
at most 64 KiB of one value. Set ``max_omission_details`` to zero to omit
the extra diagnostic. The policy decision and counts are independent of
this limit. For programmatic decisions use the status, code and property
report. Replace the malformed value from a trusted source or explicitly
remove it if it is optional.

When all entries of a required EXIF block fail serialization, preparation
can return ``ExifPackFailed`` before it builds a property report. Check
the preparation code before interpreting a zero omission count.

The report cannot establish that an arbitrary raw carrier kept each
property, that a privacy edit removed all private data or that a host
wrote the prepared output correctly. Check the preparation, edit plan
and final apply status separately.

References
----------

* `OpenEXR standard attributes <https://openexr.com/en/latest/StandardAttributes.html>`_
* `Adobe EXIF names <https://developer.adobe.com/xmp/docs/xmp-namespaces/exif/>`_
* `Adobe TIFF names <https://developer.adobe.com/xmp/docs/xmp-namespaces/tiff/>`_
