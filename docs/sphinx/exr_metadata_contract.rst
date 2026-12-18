EXR Metadata Contract
=====================

Goal
----

Define a stable representation for OpenEXR header metadata in ``MetaStore`` so
read/export workflows are deterministic and lossless.

Contract constant: ``kExrCanonicalEncodingVersion == 1``.

Key Space
---------

Each EXR attribute is keyed as ``MetaKeyKind::ExrAttribute`` with:

- ``part_index``
- attribute ``name``

Wire Contract
-------------

For EXR entries:

- ``Origin::wire_type.family = WireFamily::Other``
- ``Origin::wire_type.code = EXR type code``
- ``Origin::wire_count = raw attribute byte size``

Unknown/custom EXR attribute types are preserved as:

- ``MetaValueKind::Bytes`` raw payload
- optional ``Origin::wire_type_name`` with original EXR type string

Canonical Value Mapping
-----------------------

- ``int`` -> scalar ``I32``
- ``float`` -> scalar ``F32``
- ``double`` -> scalar ``F64``
- ``rational`` -> scalar ``SRational``
- ``string`` -> text (ASCII/UTF-8/Unknown best-effort)
- ``v2*``/``v3*`` -> numeric arrays
- ``m33*``/``m44*`` -> numeric arrays (row-major)
- ``box2*`` -> arrays ``[min.x, min.y, max.x, max.y]``
- ``compression``/``lineOrder``/``envmap``/``deepImageState`` -> scalar ``U8``
- ``timecode`` -> ``U32[2]``
- ``keycode`` -> ``I32[7]``
- ``tiledesc`` -> ``U32[3]`` (x size, y size, mode)
- complex payloads (for example ``chlist``, ``preview``, ``stringvector``)
  remain bytes in core storage

Photographic transfer
---------------------

For one rendered image, preparation selects part 0. Destinations include
JPEG, TIFF, PSD, PNG, WebP, JP2/JPH, JPEG XL, HEIC and AVIF. The same
part 0 mapping can supply compatible capture values to existing DNGs
and portable XMP to existing BMP and Netpbm images.

.. list-table::
   :header-rows: 1

   * - EXR attribute
     - Portable field
   * - ``expTime`` (float, seconds)
     - ExposureTime, positive unsigned rational
   * - ``aperture`` (float, f-number)
     - FNumber, positive unsigned rational
   * - ``isoSpeed`` (float)
     - PhotographicSensitivity, positive 16-bit integer
   * - ``capDate`` (string, local time)
     - DateTimeOriginal
   * - ``utcOffset`` (float, seconds to UTC)
     - OffsetTimeOriginal, whole minutes with the opposite sign
   * - ``latitude`` and ``longitude`` (float, degrees)
     - EXIF GPS coordinates and hemisphere references, as a pair
   * - ``altitude`` (float, metres)
     - GPS altitude magnitude and reference
   * - ``comments`` (string)
     - ImageDescription and portable description when available
   * - ``owner`` (string)
     - XMP Rights Owner. Authorship and copyright remain separate.

The offset requires a validated local capture date. Native EXIF values in the
transfer source take precedence. An existing or explicitly removed coordinate
blocks projection of the coordinate pair. Altitude has its own reference and
magnitude. Choose whether to export location data before preparing the transfer.

Comments and owner strings must be valid text of at most 65,536 bytes each.
An existing XMP Rights Owner takes precedence. Include XMP properties to
export the owner, for example with ``xmp_include_existing=True`` in Python.
Conflicting EXR values, invalid dates and unrepresentable values are omitted.
The host retains authority over pixel
layout and output color. Same-format transfer uses the native EXR host
adapter for its supported attributes and preserves their part association.

Document metadata to EXR
------------------------

``build_exr_attribute_batch_from_file`` can prepare document metadata for
an EXR host writer. The prepared batch uses EXR ``string`` attributes
assigned to part 0. The host selects the portable capture and editorial
fields it will apply. Use the EXR standard type and units when mapping a
field to a standard attribute. For example, a validated local capture
timestamp can become ``capDate`` as a string. A standard field such as
``expTime`` requires a host conversion to float seconds.

Keep channel layout, data and display windows, compression, line order,
chromaticities and output color under the EXR writer's authority. The
batch can carry descriptive strings from a layered PSD document without
changing the target's part structure or copying PSD layer data.

Reference
---------

- Decoder API: ``openmeta/exr_decode.h``
- EXR tests: ``tests/exr_decode_test.cc``
- Interop naming: ``interop_api.rst``
