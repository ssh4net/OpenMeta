Metadata Creation
=================

Create metadata by name
-----------------------

Use ``metadata_creation_tags()`` or ``metacreate --list`` to discover supported
names, aliases, types, enum choices, lists and language alternatives.
``openmeta/metadata_named.h`` accepts ordered pairs of names and values.
Use ``openmeta/metadata_create_only.h`` to add missing fields to an existing
JPEG, classic TIFF, PNG, still WebP, JP2 or PSD v1 file. The C++ output changes only
after a successful call.

.. code-block:: python

    import openmeta

    fields = [("IFD0:Artist", "A. Lee"), ("ExifIFD:ExposureCompensation", "-1/3"),
              ("IPTC:Keywords", "sky"), ("IPTC:Keywords", "night")]
    document = openmeta.create_named_metadata(fields)
    with open("photo.jpg", "rb") as source:
        edited, counts = openmeta.create_missing_metadata(source.read(), fields)

Names need a group unless ``preferred=True`` selects the first supported
location in EXIF, IPTC or XMP. A numeric enum uses a trailing ``#``.
Use a language suffix such as ``XMP-dc:Title-fr`` for a localized value.
The input budget is 1,024 assignments and 8 MiB of names and values.
A failed assignment has a zero-based index. A successful edit reports
created, preserved and rejected native entries, including companions.

When an edit adds only JPEG XMP, comments or both, OpenMeta checks the new metadata and
compares all bytes outside its segments. Only the primary image size and
secondary image offsets in a multi-picture (MPF) index may change. OpenMeta
checks the updated index against the planned values and requires identical
image data through the end of the file.

Existing camera EXIF can remain untouched even when a value would fail
typed authoring. Adding EXIF still requires a valid combined store.
A source read error stops either edit.

OpenMeta retains the RDF subject and supported frame properties on the same
JPEG. Descriptions of one subject may share a single output description.
Conflicting subjects or other preservation failures stop the edit. Verify
the original frame dimensions against the header before allocating buffers.

.. code-block:: console

    metacreate --format xmp --output photo.xmp XMP-dc:Title-fr=Ciel
    metacreate --input photo.tif --output copy.tif --preferred Artist=Lee Title=Sky

The command requires a new output path. For one metadata family,
use ``--format exif`` for TIFF bytes, ``--format iptc``
for IIM or ``--format xmp`` for an XMP packet.

An EXV sidecar combines EXIF, IPTC IIM, XMP and JPEG comments without
pixel data. Use ``create_metadata_exv`` in C++ or Python. The command
also accepts ``--preferred``, ``--synchronize`` and assignment templates.

.. code-block:: console

    metacreate --format exv --output photo.exv IFD0:Artist=Lee IPTC:Keywords=lake XMP-dc:Title=Lake

PNG and WebP support EXIF and XMP in a single request. PNG also supports
native text. For a single bare VP8 or VP8L frame, the first WebP addition
creates a VP8X header from the frame dimensions and any VP8L alpha hint.
Other layouts need an existing VP8X header. Whole-file edits keep
unselected chunks and image data unchanged. A WebP edit can change the
RIFF length and selected metadata flag bits. Neither target writes IPTC
IIM. With ``preferred=True`` an unqualified ``Keywords`` selects
``XMP-dc:Subject`` here. An explicit ``IPTC:Keywords`` fails the request.

JP2 accepts EXIF and XMP in UUID boxes with the same preferred groups
as WebP. OpenMeta preserves all unselected boxes, including unrelated
XML and codestream bytes. Supply a boxed JP2 file with a matching
codestream header. Raw codestreams, JPX and JPH are outside this API.
In a GeoJP2 file, the mapping UUID contains its own TIFF directory. The
general reader exposes its keys. Named edits keep this UUID byte-identical
and read photographic EXIF separately.

An existing PSD v1 document accepts EXIF, XMP and native IIM resources.
The header, color mode data, other resources, layer and mask data and
composite image stay unchanged. An IIM edit removes the stale IPTC digest.
The editor accepts single-channel 1-bit bitmaps without color mode data
and single-channel 8-bit indexed images with a 768-byte palette. These
two modes retain their color data and cannot accept a replacement ICC
profile.
The API cannot add EXIF Orientation to PSD or edit PSB documents.

Edit named fields
~~~~~~~~~~~~~~~~~

Use ``openmeta/metadata_named_editing.h`` for a transaction on a finalized
store or one of the six image formats above. Set ``MetadataNamedEditMode``
once per batch. ``Add`` requires every selected group to be absent.
``Replace`` and ``Remove`` require each group to exist. ``Append`` extends
repeatable lists in order and can start a new list. Unchanged callers of
``create_missing_metadata`` retain the create-only policy.

.. code-block:: python

   updated, counts = openmeta.edit_named_metadata(
       image, [("XMP-dc:Subject", "night")], mode="append"
   )
   revised = document.edit_named_metadata(
       [("XMP-dc:Title-fr", "")], mode="remove"
   )

Use ``synchronize=True`` to include supported native peers. Replacement
updates the whole group. Append requires matching prefixes on existing
peers. Supply all existing children when replacing a structured record.
Remove an entire record array by its property name. Localized fields
select a single language. Use ``entry.is_deleted`` and ``entry.is_dirty``
to identify deletion intent in the returned document.

The image API counts native additions and removals, including companions.
Each JPEG comment or PNG text chunk counts once. A failed transaction
leaves the output unchanged. Rewriting embedded EXIF on the same image
preserves existing frame properties such as ``YCbCrPositioning`` without
certifying their accuracy. A logical deletion can leave unreferenced
bytes in the image. Use a separate workflow for secure erasure.

When adding a missing IFD0 field, the editor can retain padded MakerNote
text in still WebP or a UTF-8 description stored as TIFF ASCII and a
short ``DateTime`` in PSD v1. It checks the original TIFF bytes except
for the first directory offset. This path only adds fields and leaves
the old values as written.

Named JPEG edits that select only XMP, IPTC-IIM or comments leave
MakerNotes opaque. OpenMeta checks the outer EXIF and verifies its
original bytes. Selecting EXIF directly or through a synchronized peer
requires a full read.

When editing IPTC, OpenMeta checks every Photoshop APP13 dataset in
order. An empty IPTC resource and zero padding after complete datasets
are allowed. An unexplained tail or IPTC stored inside EXIF blocks the
edit. A mixed APP13 can split into separate markers. Other Photoshop
resources retain their bytes and order. OpenMeta does not recalculate
an existing Photoshop IPTC digest.

A single standard APP1 XMP packet with an empty RDF
document can accept new properties after structural validation. A
packet with no decoded fields can still contain material that cannot be
rewritten. Such a packet blocks the XMP change.

For a JPEG or JP2 with mixed EXIF spellings, scalar ISO or certain
image-specific XMP properties, the editor changes only selected roots
in the original XML. This requires one complete writable UTF-8 packet,
a single RDF subject and unique roots. A single JPEG packet must fit
in 65,502 bytes. JP2 writes the edited packet in an XMP UUID box.
An untouched motion photo reference may point to missing data and
an old compression value may disagree with the image header. Check the
actual image before using either value.

On the same PSD v1 document, an unrelated edit can retain a plain
``crs:AlreadyApplied`` scalar of ``True`` or ``False``. When the only
value that would be lost is ``exif:ColorSpace="-1"``, the editor can
keep it in the original XML. This requires a single writable XMP
resource with one RDF subject and unique roots. These rules leave
filtering for transfer to another image unchanged.

Named JPEG edits also support one standard XMP packet linked to one
complete Extended XMP packet. The same names address either packet.
Both must use UTF-8 and describe one RDF subject. A top-level property
can occur only once across the pair. Extra groups, missing or overlapping
chunks and an incorrect identifier stop the XMP edit. A packet identifier
links the data and provides no proof of authenticity.

OpenMeta keeps the original XML of unselected properties. A change confined
to the standard packet preserves the extension chunks byte for byte. If
the standard packet would exceed 65,502 bytes, edited properties can move
to the existing extension. Updating the extension rebuilds its identifier
and chunks. Removing its last property retires the link when the remaining
data fits in the standard packet. OpenMeta refuses to remove a packet
if that would discard an XML comment outside the selected properties.
The 64 MiB raw metadata limit still applies.
See :doc:`writer_target_contract` for the separate transfer option
that creates a new linked pair.

The writer preserves empty standard lists and groups scalar fields and
arrays of a nested resource under one element, such as ``crs:Parameters``.
It recognizes both ``rdf:about`` and legacy ``about`` on a description.
Conflicting subjects or an ``ID`` or ``nodeID`` on a top-level description
prevent an XMP rewrite. A JPEG comment edit can still leave that packet
untouched.

.. code-block:: console

   metacreate --input first.jpg --output second.jpg --edit replace --synchronize IFD0:Artist=Lee
   metacreate --input second.jpg --output third.jpg --edit remove JPEG:Comment

Native comments and PNG text
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Use ``JPEG:Comment`` for ordered UTF-8 comments up to 65,533 bytes each.
An existing COM protects the complete list, even between scans. For PNG,
use explicit names such as ``PNG:Title``, ``PNG:Title-fr`` or repeated
``PNG:Collection``. PNG text can accompany EXIF and XMP. Each
keyword and language forms a group. An omitted language means untagged
text. A language suffix adds a language entry before its text entry.
Existing text remains in place. Synchronization checks the complete
requested sequence in each occupied group.

``create_metadata_text_frames`` supplies complete markers or chunks to
an encoder. It emits JPEG COM or uncompressed PNG iTXt in request order.
Place PNG chunks before IDAT. The command-line equivalents are
``--format jpeg-com`` and ``--format png-text``.

Input templates
~~~~~~~~~~~~~~~

In C++ include ``openmeta/metadata_template.h`` and call
``parse_metadata_template`` with ``MetadataTemplateFormat::Json`` or
``MetadataTemplateFormat::Csv``. The move-only ``MetadataTemplate`` owns
the strings borrowed by ``assignments()``. A parse failure preserves the
previous contents. Python returns an immutable tuple of pairs.

.. code-block:: python

    import openmeta as om

    fields = om.parse_metadata_template('{"JPEG:Comment":["proof","summer"]}', "json")
    markers = om.create_metadata_text_frames(om.ContainerFormat.Jpeg, fields)

JSON accepts a flat object or an array of records. A string array expands
to repeated assignments. Numeric spelling is preserved. CSV accepts ordered
``name,value`` pairs or a table with names in the first row. Only the
wide table omits empty cells. An optional ``SourceFile`` label selects
exactly one record. Without a selector the input must have one record.
The input limit is 16 MiB of UTF-8. Each record must fit the named limits.
Field names and values are checked by the selected creation call.

.. code-block:: console

    metacreate --input photo.png --output tagged.png --csv table.csv --source-file photo.png
    metacreate --format jpeg-com --output proof.com --json comments.json

The CLI reads one template and adds any direct assignments after its
fields. The selector is a label and never opens a file. Duplicate
singletons fail the request.

Catalog and synchronization
~~~~~~~~~~~~~~~~~~~~~~~~~~~

Contract 3 provides 385 primary names. They include 11 IFD0, 101 ExifIFD,
31 GPS, one composite ISO, 27 IPTC, 193 XMP, one JPEG and 20 PNG assignments. Use native
APEX units for shutter and aperture values. ``LensSpecification`` takes
four numbers in minimum and maximum focal length order followed by their
maximum apertures. Speed, distance and direction require their unit or
reference fields. GPS time is UTC.

``synchronize=True`` in Python and ``MetadataNamedOptions::synchronize`` in
C++ reconcile the 20 shared IPTC and XMP fields. The EXIF bridge covers
description, a single creator and copyright. Digital creation time uses
EXIF DateTimeDigitized, XMP CreateDate and the corresponding IPTC pair.
Conflicts and precision loss fail the request. A synchronized edit
requires existing selected values to agree with the request.

.. code-block:: console

    metacreate --input photo.jpg --output tagged.jpg --synchronize IFD0:Artist=Lee IPTC:City=Rome

IIM dates and contacts
~~~~~~~~~~~~~~~~~~~~~~

Version 0.8.70 adds seven named IIM datasets. Supply a time with its
matching date. A date alone can have year, month or day precision.
Use the IPTC prefix. Unqualified ``DateCreated`` with ``preferred`` keeps
its Photoshop XMP meaning.

.. code-block:: console

    metacreate --format iptc --output session.iim IPTC:DateCreated=2024-02-29 IPTC:TimeCreated=08:15:40+09:00 IPTC:DigitalCreationDate=20240301 IPTC:DigitalCreationTime=120000Z

Synchronization relates the first pair to ``photoshop:DateCreated``.
The digital pair needs a complete time to synchronize with EXIF.
A date replacement clears an omitted time. Synchronized removal of a
time requires the date too. Fractional seconds fail the request.
The native-only fields ``IPTC:OriginatingProgram``, ``IPTC:ProgramVersion``
and repeated ``IPTC:Contact`` take at most 32, 10 and 128 encoded bytes
per value. Use ``--loss-policy preserve`` to reject a transfer when no
selected destination carrier retains a requested value.

Versioned EXIF and capture records
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Version 0.8.64 adds 41 names covering 24 native EXIF tags. Use the four
digits of ``ExifVersion`` or an existing image version. OpenMeta rejects
conflicting versions. EXIF 3 text can use UTF-8. Photographer and editor
require Artist. Firmware and processing software require Software.
For non-ASCII ``UserComment`` the UNICODE identifier precedes UTF-8 in
EXIF 3 or UTF-16LE with a byte order mark in earlier or unversioned files.
ExifTool 12.76 and 13.68 can display the EXIF 3 form incorrectly.

.. code-block:: console

    metacreate --format exif --output camera.exif IFD0:Artist=Lee ExifIFD:Photographer=Lee 'ExifIFD:SubjectArea=300 200 40 20' ExifIFD:ExifVersion=0300

Use ``0300`` or ``0310`` for the development, correction and learning
fields. Use usage and intention pairs for ``LearningOptOutIn`` with
usage zero first. ``SubjectLocation`` takes X and Y. ``SubjectArea``
also accepts a diameter or a width and height. Image edits check the
area against the encoded image before orientation.

Submit a complete composite group. For OECF and spatial frequency
response, supply dimensions, one name per column and one rational per
cell. Device settings use dimensions and a list of strings. See the
:doc:`translation` reference for the binary layouts and limits.
The serializer owns directory links and the generated GPS version.

Structured and custom XMP
~~~~~~~~~~~~~~~~~~~~~~~~~

OpenMeta 0.8.57 adds 58 names for creator contacts, locations, licensees,
rights owners, accessibility text, genre, scene and subject codes, and IPTC
and MWG image regions. Rebuild C++ clients
with the expanded ``MetadataNamedOptions`` on development ABI 4.

Use the qualified names in ``metacreate --list``. Replace each ``[]`` in a
record path with an index starting at one. Records may arrive out of order.
Leave no gaps within a parent. Repeat list fields in item order and use
a language suffix for localized text. Populated record and list roots are
preserved as a whole during create-only edits.

.. code-block:: console

    metacreate --format xmp --output place.xmp XMP-iptcCore:CreatorCity=Rome 'XMP-iptcExt:LocationCreated[1]/City=Paris' 'XMP-iptcExt:LocationShown[1]/City=Florence'

IPTC Core ``AltTextAccessibility`` and ``ExtDescrAccessibility`` accept
language suffixes. ``IntellectualGenre`` is plain text. Repeat ``Scene``
and ``SubjectCode`` for each code. Supply six and eight ASCII digits,
respectively, including leading zeros. The caller checks vocabulary
membership. These properties use XMP only.

OpenMeta 0.8.63 adds 80 names for IPTC Extension and PLUS, including
event translations, organizations, AI source details, people, products,
artwork, registry entries, licenses and release status. Each property in
section 11 of the IPTC Photo Metadata Standard 2025.1 has at least one
named path. Check ``metacreate --list`` for the supported members.

.. code-block:: console

    metacreate --format xmp --output exhibit.xmp XMP-iptcExt:Event=Show 'XMP-iptcExt:ArtworkOrObject[1]/AOTitle=Bridge' 'XMP-plus:Licensor[1]/LicensorName=Studio'

Supply ``CvTermId`` for each controlled term, ``xmp:Identifier`` for
each contributor and both ``RegOrgId`` and ``RegItemId`` for each
registry entry. Supply the expression or its link in each rights record.
PLUS controlled choices take full vocabulary URIs. Use at most three
creators, copyright owners and licensors per list and one supplier.
Licensors are ordered as in the PLUS XMP schema and ExifTool. IPTC
section 11.24 lists an unordered bag.

Version 0.8.70 adds six address fields and two telephone pairs to each
licensor. Supply ``LicensorTelephone1`` and ``LicensorTelephoneType1``
together and use suffix 2 for the second pair. The type takes the full
PLUS vocabulary URI ending in ``work``, ``home``, ``cell``, ``fax`` or ``pager``.
For ``XMP-plus:CopyrightStatus`` use ``http://ns.useplus.org/ldf/vocab/``
followed by ``CS-PRO``, ``CS-PUB`` or ``CS-UNK``.

Each location record has separate ``LocationId`` and ``xmp:Identifier``
lists of absolute URIs. Supply both coordinates together as signed
degrees or XMP coordinate text. Supply nonnegative metres in
``exif:GPSAltitude`` and a matching ``exif:GPSAltitudeRef`` of 0 or 1.

.. code-block:: console

    metacreate --format xmp --output place.xmp 'XMP-iptcExt:LocationShown[1]/exif:GPSLatitude=12.25' 'XMP-iptcExt:LocationShown[1]/exif:GPSLongitude=-34.5' 'XMP-iptcExt:LocationShown[1]/xmp:Identifier=urn:place:42'

Transfer with ``omit_gps`` filters these coordinates and altitudes.
Location names and identifiers remain. The ``omit_personal`` option filters
IIM contacts and PLUS party records and retains the copyright status.

``LocationCreated`` accepts one record. ``LocationShown`` accepts multiple
records. Each ``ImageRegion[n]/RegionBoundary`` needs ``rbShape`` and
``rbUnit``. Use ``relative`` or ``pixel`` units. Rectangles take ``rbX``,
``rbY``, ``rbW`` and ``rbH`` from the top left. Circles take a center
and horizontal radius ``rbRx``. Polygons take ordered ``rbVertices[n]``
with paired ``rbX`` and ``rbY``. MWG areas use normalized center coordinates
and require matching pixel dimensions in ``AppliedToDimensions``. Create-only
edits check pixel bounds against the encoded canvas or primary TIFF directory,
before display orientation. A detached XMP packet cannot verify the image.
For localized fields on an existing region, ``PreserveCustom`` keeps each
namespace distinct even when two fields share a local name. With
``KnownPortableOnly`` the writer filters the custom fields.

Use ``--xmp-namespace PREFIX=URI`` and ``--xmp-field XMP-PREFIX:PATH=TYPE``
for custom properties. In C++ supply borrowed ``xmp_namespaces`` and
``xmp_fields`` spans. Python accepts two dictionaries.

.. code-block:: python

    import openmeta as om

    groups = {"urn:example:lab": "lab"}
    schema = {"XMP-lab:Session/Crew": "seq",
              "XMP-lab:Session/Crew[]/Name": "text"}
    doc = om.create_named_metadata(
        [("XMP-lab:Session/Crew[1]/Name", "Lee")],
        xmp_namespaces=groups, xmp_fields=schema,
    )
    packet, report = doc.dump_xmp_portable(
        include_existing_xmp=True,
        existing_namespace_policy=om.XmpExistingNamespacePolicy.PreserveCustom,
        preferred_prefixes=groups,
    )

Field types are ``text``, ``struct``, ``bag``, ``seq`` and ``lang_alt``.
An indexed record can carry the ``?rdf:type`` qualifier. A request can
supply 64 namespace bindings and 1,024 declarations within the combined
8 MiB text budget. Unused declarations emit nothing. The tree must also
fit the limits in :doc:`structured_xmp_editing`. Pass
``preserve_custom_xmp_structures=True`` when reading it back in Python.

Shared descriptive reconciliation (0.8.27)
------------------------------------------

C++ contract 1 resolves five DC/IPTC fields and an opt-in EXIF bridge in one
externally visible transaction. Custom-XMP retention reaches high-level readers
and file helpers through an explicit flag. Authority, deletion, limits and
subsequent destination XMP precedence remain explicit. Use matching 0.8.27
headers/binaries within unfrozen ABI 4. See :doc:`descriptive_reconciliation`.

``openmeta/metadata_creation.h`` is the first high-level Creation contract for
fresh metadata. A host supplies logical fields instead of wire tag IDs or XMP
namespace paths. OpenMeta validates the complete request and returns a
finalized ``MetaStore`` containing canonical portable-XMP entries.

The API is experimental and versioned by
``kMetadataCreationContractVersion == 3``.

C++ example
-----------

.. code-block:: cpp

   #include "openmeta/metadata_creation.h"

   #include <array>

   const std::array fields = {
       openmeta::make_metadata_creation_text(
           openmeta::MetadataCreationFieldKind::Title, "Evening frame"),
       openmeta::make_metadata_creation_text(
           openmeta::MetadataCreationFieldKind::Creator, "Alice"),
       openmeta::make_metadata_creation_text(
           openmeta::MetadataCreationFieldKind::Keyword, "night"),
       openmeta::make_metadata_creation_u32(
           openmeta::MetadataCreationFieldKind::Orientation, 6),
       openmeta::make_metadata_creation_urational(
           openmeta::MetadataCreationFieldKind::ExposureTime, 1, 125),
   };

   openmeta::MetadataCreationRequest request;
   request.fields = fields;

   openmeta::MetaStore store;
   const openmeta::MetadataCreationResult result =
       openmeta::create_metadata(request, &store);

The call is transactional. The output is replaced only after every field
passes validation and the new store is finalized. An empty request creates an
empty finalized store.

Current mapping
---------------

.. list-table::
   :header-rows: 1
   :widths: 20 18 38 24

   * - Logical field
     - Input type
     - Portable-XMP property
     - Constraint
   * - ``Title``
     - Text
     - ``dc:title[x-default]``
     - Singleton
   * - ``Description``
     - Text
     - ``dc:description[x-default]``
     - Singleton
   * - ``Creator``
     - Text
     - ``dc:creator[n]``
     - Additive ordered sequence
   * - ``Keyword``
     - Text
     - ``dc:subject[n]``
     - Additive bag
   * - ``Copyright``
     - Text
     - ``dc:rights[x-default]``
     - Singleton
   * - ``RightsUsageTerms``
     - Text
     - ``xmpRights:UsageTerms[x-default]``
     - Singleton
   * - ``Credit`` / ``Source``
     - Text
     - ``photoshop:Credit`` / ``photoshop:Source``
     - Singleton
   * - ``CreateDate`` / ``ModifyDate``
     - Text
     - ``xmp:CreateDate`` / ``xmp:ModifyDate``
     - Validated partial date or full timestamp
   * - ``Rating``
     - Signed integer
     - ``xmp:Rating``
     - ``-1..5``
   * - ``Label``
     - Text
     - ``xmp:Label``
     - Singleton
   * - ``CameraMake`` / ``CameraModel``
     - Text
     - ``tiff:Make`` / ``tiff:Model``
     - Singleton
   * - ``Software``
     - Text
     - ``xmp:CreatorTool``
     - Singleton
   * - ``DateTimeOriginal``
     - Text
     - ``exif:DateTimeOriginal``
     - Validated partial date or full timestamp
   * - ``Orientation``
     - Unsigned integer
     - ``tiff:Orientation``
     - EXIF index ``1..8``
   * - ``PixelWidth`` / ``PixelHeight``
     - Unsigned integer
     - ``exif:ExifImageWidth`` / ``exif:ExifImageHeight``
     - Nonzero
   * - ``ColorSpace``
     - Unsigned integer
     - ``exif:ColorSpace``
     - ``1..65535``
   * - ``ExposureTime`` / ``FNumber`` / ``FocalLength``
     - Unsigned rational
     - Matching ``exif`` property
     - Nonzero numerator and denominator
   * - ``IsoSensitivity``
     - Unsigned integer
     - ``exif:ISO``
     - Nonzero
   * - ``GpsLatitude`` / ``GpsLongitude``
     - Signed angle, exact DMS or coordinate text
     - ``exif:GPSLatitude`` / ``exif:GPSLongitude``
     - Supply the matching hemisphere for DMS
   * - ``GpsAltitude``
     - Signed metres or magnitude and reference
     - ``exif:GPSAltitude`` and ``exif:GPSAltitudeRef``
     - Metres relative to sea level
   * - ``GpsTimestamp``
     - Timestamp with time zone
     - ``exif:GPSTimeStamp``
     - Translates to UTC date and time
   * - ``GpsImageDirection``
     - Rational degrees and reference
     - ``exif:GPSImgDirection`` and ``exif:GPSImgDirectionRef``
     - True or magnetic north
   * - ``GpsHorizontalError`` / ``GpsMapDatum``
     - Rational metres / printable ASCII
     - ``exif:GPSHPositioningError`` / ``exif:GPSMapDatum``
     - Horizontal error also accepts exact text
   * - ``FocalLengthIn35mmFilm``
     - Unsigned integer
     - ``exif:FocalLengthIn35mmFilm``
     - Zero means unknown. Portable output retains the older Format alias.
   * - ``LensMake`` / ``LensModel``
     - Text
     - ``exifEX:LensMake`` / ``exifEX:LensModel``
     - Lens manufacturer and model
   * - ``SubjectDistance``
     - Unsigned rational
     - ``exif:SubjectDistance``
     - Positive metres. Numerators 0 and UINT32_MAX are reserved
   * - ``DigitalSourceType``
     - Text
     - ``Iptc4xmpExt:DigitalSourceType``
     - Canonical IPTC Digital Source Type URI

See :doc:`transfer_editing` for dates, time zones, EXIF translation and
custom properties.

Altitude and direction each create two entries for one logical field. Use
``make_metadata_creation_angle`` with signed decimal degrees or
``make_metadata_creation_angle_dms`` for exact seconds with a finite
decimal representation. Python omits the ``make_`` prefix. For a paired
position update in an existing file, see :doc:`gps_editing`.

Validation and threading
------------------------

Text must be non-empty valid UTF-8 containing XML 1.0 character data. Hard
limits are 1024 fields, 1 MiB of text per field, and 8 MiB of text per request.
Request limits may lower but not raise those bounds. CreateDate and ModifyDate retain
the input text. The navigation translator checks the GPS timestamp syntax.

The function uses no global state. Concurrent calls are safe when each call
uses a distinct output store.

Python
------

.. code-block:: python

   import openmeta

   K = openmeta.MetadataCreationFieldKind
   document = openmeta.create_metadata([
       openmeta.metadata_creation_text(K.Title, "Evening frame"),
       openmeta.metadata_creation_text(K.Creator, "Alice"),
       openmeta.metadata_creation_u32(K.Orientation, 6),
       openmeta.metadata_creation_urational(K.ExposureTime, 1, 125),
   ])

The returned object is a normal ``Document``. Invalid requests raise
``ValueError`` with the C++ status and rejected field index.

Use the matching transactional Editing API to modify these fields in an
existing finalized store. See :doc:`editing`.

Scope and safety
----------------

Creation emits canonical portable-XMP entries so existing sidecar and transfer
writers can consume the result without original file-layout information.
Direct EXIF/IPTC projection is not implied by this API. Use the explicit
Translation steps for supported creation dates, common technical EXIF fields,
common capture EXIF fields, and common descriptive IPTC fields; see
:doc:`translation`.

Dimensions, orientation, and color space must describe destination pixels.
They must not be copied from a differently sized, rotated, converted, or
color-transformed source image. C++ hosts that know exact keys and types can
use :doc:`generic_authoring` for direct EXIF/IPTC construction and safe
scalar/indexed custom XMP. Full arbitrary RDF structures and fresh ICC profile
construction remain outside the current authoring scope.
