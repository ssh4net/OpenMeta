Edit a camera position
======================

Use the position editor for an existing JPEG, PNG or TIFF. It preserves
unrelated EXIF, other GPS fields and the encoded image. It does not use
sidecars. The prepared transfer API can instead replace entire carriers.

.. code-block:: python

   import openmeta as om

   result = om.edit_gps_position_file(
       "input.jpg", output_path="output.jpg",
       latitude_deg=38.7177288896667, longitude_deg=-9.1242616291111,
       second_decimals=7,
       altitude_above_sea_level_m=33.05, altitude_decimals=2,
       xmp_policy=om.GpsXmpPolicy.SyncExisting,
   )
   if not result.ok:
       raise RuntimeError(result.status_name, result.message)

The Python bytes call returns ``(updated_bytes, result)``. For C++, include
``openmeta/gps_edit.h`` and pass ``GpsPositionEdit`` to ``edit_gps_position``
or ``edit_gps_position_file``. Check ``result.ok()``. A failed edit leaves the
output vector or destination file untouched. Existing files require explicit
overwrite permission. Hosts must serialize competing writes.

Position is a pair. Keep, set or remove altitude independently. Python uses
``remove_position=True`` and ``remove_altitude=True``. Omitted values stay
unchanged. Supply signed degrees and specify 0 through 7 fractional digits
of an arcsecond. Altitude is signed metres above sea level with an independent
precision of 0 through 7 digits. The conversion rounds once with ties to even.
The host supplies the datum and converts ellipsoid heights.

A missing GPS version defaults to 2.3.0.0 on creation. Existing valid versions
are preserved. GPS 2.4 uses native references 2 and 3 for sea-level altitude.
The first two policies below require Expat to inspect an existing XMP packet.

* ``FailOnConflict`` refuses stale or incomplete selected XMP pairs.
* ``SyncExisting`` updates or removes matching simple XMP properties while
  preserving unrelated XML. It never creates a packet or missing properties.
* ``PreserveExisting`` explicitly accepts possible disagreement with EXIF.

The result counts native tags and XMP properties separately. Repeating the
same edit leaves bytes unchanged. A different edit can append a new TIFF
directory and eventually exceed JPEG APP1 capacity. Removal leaves old
bytes in the file and is unsuitable for privacy erasure. Set
``max_file_bytes`` and ``max_output_bytes`` to limit whole-file size. The
editor refuses ambiguous carriers, unsafe private-offset relocation and
unsupported layouts. It does not validate decoded pixels.

See :doc:`creation`, :doc:`editing` and :doc:`translation` for metadata stores.
