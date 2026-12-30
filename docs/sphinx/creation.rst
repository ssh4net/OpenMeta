Metadata Creation
=================

Create metadata by name
-----------------------

Use ``metadata_creation_tags()`` or ``metacreate --list`` to discover supported
names, aliases, types, enum choices, lists and language alternatives.
``openmeta/metadata_named.h`` accepts ordered pairs of names and values.
Use ``openmeta/metadata_create_only.h`` to add missing fields to an existing
JPEG or classic TIFF. The C++ output changes only after a successful call.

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

.. code-block:: console

    metacreate --format xmp --output photo.xmp XMP-dc:Title-fr=Ciel
    metacreate --input photo.tif --output copy.tif --preferred Artist=Lee Title=Sky

The command requires a new output path. A detached output can contain one
family of metadata. Use ``--format exif`` for TIFF bytes, ``--format iptc``
for IIM or ``--format xmp`` for an XMP packet.

Catalog and synchronization
~~~~~~~~~~~~~~~~~~~~~~~~~~~

Contract 2 provides 157 primary names. They include 11 IFD0, 60 ExifIFD,
31 GPS, one composite ISO, 20 IPTC and 34 XMP assignments. Use native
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

Non-ASCII prefixed comments, version-specific tags, image layout and
calibration, related files, private structures and image-relative coordinates
need their own encoding or image context. The named catalog leaves them out.
The serializer owns directory links and the generated GPS version.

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
