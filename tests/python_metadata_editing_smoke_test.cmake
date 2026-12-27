cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED OPENMETA_PYTHON_EXECUTABLE OR OPENMETA_PYTHON_EXECUTABLE STREQUAL "")
  message(FATAL_ERROR "OPENMETA_PYTHON_EXECUTABLE is required")
endif()
if(NOT EXISTS "${OPENMETA_PYTHON_EXECUTABLE}")
  message(FATAL_ERROR "Python executable not found: ${OPENMETA_PYTHON_EXECUTABLE}")
endif()
if(NOT DEFINED OPENMETA_PYTHONPATH OR OPENMETA_PYTHONPATH STREQUAL "")
  message(FATAL_ERROR "OPENMETA_PYTHONPATH is required")
endif()

if(NOT DEFINED WORK_DIR OR WORK_DIR STREQUAL "")
  set(WORK_DIR "${CMAKE_CURRENT_BINARY_DIR}/_python_metadata_editing_smoke")
endif()
file(MAKE_DIRECTORY "${WORK_DIR}")

set(_py_code
"import openmeta

K = openmeta.MetadataCreationFieldKind
source = openmeta.create_metadata([
    openmeta.metadata_creation_text(K.Title, 'Before'),
    openmeta.metadata_creation_text(K.Creator, 'Alice'),
    openmeta.metadata_creation_text(K.Creator, 'Bob'),
    openmeta.metadata_creation_text(K.Keyword, 'night'),
    openmeta.metadata_creation_i32(K.Rating, 1),
])
edited = source.edit_metadata([
    openmeta.metadata_edit_set(
        openmeta.metadata_creation_text(K.Title, 'After')),
    openmeta.metadata_edit_set(
        openmeta.metadata_creation_text(K.Creator, 'Carol'), 1),
    openmeta.metadata_edit_add(
        openmeta.metadata_creation_text(K.Keyword, 'city')),
    openmeta.metadata_edit_remove(K.Creator, 0),
    openmeta.metadata_edit_set(
        openmeta.metadata_creation_i32(K.Rating, 5)),
])

assert openmeta.METADATA_EDITING_CONTRACT_VERSION == 3
assert source.entry_count == 5
assert edited.entry_count == 6
assert edited.path == ''
assert edited.build_transfer_source_snapshot().entry_count == 6

source_packet, _ = source.dump_xmp_portable(
    include_exif=False,
    include_iptc=False,
    include_existing_xmp=True,
)
edited_packet, _ = edited.dump_xmp_portable(
    include_exif=False,
    include_iptc=False,
    include_existing_xmp=True,
)
assert b'Before' in source_packet
assert b'Alice' in source_packet
assert b'After' in edited_packet
assert b'Carol' in edited_packet
assert b'city' in edited_packet
assert b'<xmp:Rating>5</xmp:Rating>' in edited_packet
assert b'Before' not in edited_packet
assert b'Alice' not in edited_packet

try:
    source.edit_metadata([
        openmeta.metadata_edit_add(
            openmeta.metadata_creation_text(K.Title, 'duplicate')),
    ])
except ValueError as exc:
    assert 'singleton_already_exists at operation 0' in str(exc)
else:
    raise AssertionError('duplicate singleton edit was accepted')

replaced = source.edit_metadata([
    openmeta.metadata_edit_remove_all(K.Title),
    openmeta.metadata_edit_add(
        openmeta.metadata_creation_text(K.Title, 'Replacement')),
])
replaced_packet, _ = replaced.dump_xmp_portable(
    include_exif=False,
    include_iptc=False,
    include_existing_xmp=True,
)
assert b'Replacement' in replaced_packet
assert b'Before' not in replaced_packet

dates = openmeta.create_metadata([
    openmeta.metadata_creation_text(
        K.CreateDate, '2024-08-30T01:02:03-02:30'),
    openmeta.metadata_creation_text(
        K.DateTimeOriginal, '2024-08-28T10:11:12.500Z'),
])
translated_dates = dates.translate_creation_dates(
    date_created_to_iptc_created=False)
assert openmeta.METADATA_DATE_TRANSLATION_CONTRACT_VERSION == 3
assert translated_dates.entry_count == dates.entry_count + 8
assert dates.entry_count == 2
translated_packet, _ = translated_dates.dump_xmp_portable(
    include_existing_xmp=True,
    conflict_policy=openmeta.XmpConflictPolicy.ExistingWins,
)
assert b'2024-08-30T01:02:03-02:30' in translated_packet
assert b'2024-08-28T10:11:12.500Z' in translated_packet

fractional = openmeta.create_metadata([
    openmeta.metadata_creation_text(
        K.CreateDate, '2024-08-30T01:02:03.125Z'),
])
try:
    fractional.translate_creation_dates(
        date_created_to_iptc_created=False)
except ValueError as exc:
    assert 'unsupported_precision for xmp_create_date' in str(exc)
else:
    raise AssertionError('lossy IPTC date translation was accepted')
fractional_exif = fractional.translate_creation_dates(
    create_date_to_iptc_digital_creation=False,
    date_created_to_iptc_created=False,
    date_time_original_to_exif_original=False,
)
assert fractional_exif.entry_count == fractional.entry_count + 3

technical = openmeta.create_metadata([
    openmeta.metadata_creation_text(
        K.ModifyDate, '2026-08-31T12:34:56.125+09:00'),
    openmeta.metadata_creation_text(K.CameraMake, 'OpenMeta Camera'),
    openmeta.metadata_creation_text(K.CameraModel, 'OM-1'),
    openmeta.metadata_creation_text(K.Software, 'OpenMeta Python'),
])
translated_technical = technical.translate_technical_metadata()
assert openmeta.METADATA_TECHNICAL_TRANSLATION_CONTRACT_VERSION == 2
assert translated_technical.entry_count == technical.entry_count + 6
assert technical.entry_count == 4

# Accepted timestamp owners carry absent companion intent even with no native input.
naive_dates = openmeta.create_metadata([
    openmeta.metadata_creation_text(K.CreateDate, '2026-09-30T01:02:03'),
    openmeta.metadata_creation_text(K.DateTimeOriginal, '2026-09-30T01:02:03'),
    openmeta.metadata_creation_text(K.ModifyDate, '2026-09-30T01:02:03'),
])
naive_native = naive_dates.translate_creation_dates(
    create_date_to_iptc_digital_creation=False,
    date_created_to_iptc_created=False,
).translate_technical_metadata()
assert naive_native.entry_count == naive_dates.entry_count + 9
naive_probe = openmeta.unsafe_transfer_snapshot_probe(
    naive_native.build_transfer_source_snapshot(),
    target_format=openmeta.TransferTargetFormat.Tiff,
    edit_target_path='memory_timestamp.tiff',
    target_bytes=bytes([73, 73, 42, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0]),
    include_edited_bytes=True,
)
assert naive_probe['overall_status'] == openmeta.TransferStatus.Ok, naive_probe
assert naive_probe['tiff_ifd0_removals'] == [], naive_probe
assert naive_probe['tiff_exif_removals'] == [0x9010, 0x9011, 0x9012, 0x9290, 0x9291, 0x9292], naive_probe
assert naive_probe['tiff_merge_existing_exif'] is True, naive_probe
assert naive_probe['edit_apply_status'] == openmeta.TransferStatus.Ok, naive_probe
assert isinstance(naive_probe['edited_bytes'], (bytes, bytearray))
removed_owners = naive_dates.edit_metadata([
    openmeta.metadata_edit_remove_all(K.CreateDate),
    openmeta.metadata_edit_remove_all(K.DateTimeOriginal),
    openmeta.metadata_edit_remove_all(K.ModifyDate),
])
removed_native = removed_owners.translate_creation_dates(
    conflict_policy=openmeta.MetadataDateTranslationConflictPolicy.ReplaceExisting,
    create_date_to_iptc_digital_creation=False,
    date_created_to_iptc_created=False,
).translate_technical_metadata(
    conflict_policy=openmeta.MetadataTechnicalTranslationConflictPolicy.ReplaceExisting,
)
removed_probe = openmeta.unsafe_transfer_snapshot_probe(
    removed_native.build_transfer_source_snapshot(),
    target_format=openmeta.TransferTargetFormat.Tiff,
    edit_target_path='memory_timestamp.tiff',
    target_bytes=bytes(naive_probe['edited_bytes']),
    include_edited_bytes=True,
)
assert removed_probe['overall_status'] == openmeta.TransferStatus.Ok, removed_probe
assert removed_probe['tiff_ifd0_removals'] == [0x0132], removed_probe
assert removed_probe['tiff_exif_removals'] == [0x9003, 0x9004, 0x9010, 0x9011, 0x9012, 0x9290, 0x9291, 0x9292], removed_probe

non_ascii_technical = openmeta.create_metadata([
    openmeta.metadata_creation_text(K.CameraMake, 'M' + chr(0xe4) + 'ke'),
])
try:
    non_ascii_technical.translate_technical_metadata()
except ValueError as exc:
    assert 'non_ascii_source for tiff_make' in str(exc)
else:
    raise AssertionError('non-ASCII EXIF technical translation was accepted')

capture = openmeta.create_metadata([
    openmeta.metadata_creation_urational(K.ExposureTime, 1, 125),
    openmeta.metadata_creation_urational(K.FNumber, 28, 10),
    openmeta.metadata_creation_u32(K.IsoSensitivity, 400),
    openmeta.metadata_creation_urational(K.FocalLength, 50, 1),
])
translated_capture = capture.translate_capture_metadata()
assert openmeta.METADATA_CAPTURE_TRANSLATION_CONTRACT_VERSION == 3
assert translated_capture.entry_count == capture.entry_count + 4
assert capture.entry_count == 4

oversized_iso = openmeta.create_metadata([
    openmeta.metadata_creation_u32(K.IsoSensitivity, 70000),
])
try:
    oversized_iso.translate_capture_metadata()
except ValueError as exc:
    assert 'value_out_of_range for xmp_iso' in str(exc)
else:
    raise AssertionError('out-of-range native EXIF ISO was accepted')

geometry = openmeta.create_metadata([
    openmeta.metadata_creation_u32(K.Orientation, 6),
    openmeta.metadata_creation_u32(K.PixelWidth, 640),
    openmeta.metadata_creation_u32(K.PixelHeight, 480),
])
target = openmeta.TransferTargetImageSpec()
target.has_dimensions = True
target.width = 640
target.height = 480
target.has_orientation = True
target.orientation = 6
translated_geometry = geometry.translate_image_geometry(target)
assert openmeta.METADATA_GEOMETRY_TRANSLATION_CONTRACT_VERSION == 1
assert translated_geometry.entry_count == geometry.entry_count + 5
assert geometry.entry_count == 3

mismatch = openmeta.TransferTargetImageSpec()
mismatch.has_dimensions = True
mismatch.width = 480
mismatch.height = 640
mismatch.has_orientation = True
mismatch.orientation = 6
try:
    geometry.translate_image_geometry(mismatch)
except ValueError as exc:
    assert 'target_image_spec_mismatch for xmp_dimensions' in str(exc)
else:
    raise AssertionError('mismatched target image geometry was accepted')

descriptive = openmeta.create_metadata([
    openmeta.metadata_creation_text(K.Title, 'Night ' + chr(0x666f)),
    openmeta.metadata_creation_text(K.Creator, 'Alice'),
    openmeta.metadata_creation_text(K.Creator, 'Bob'),
    openmeta.metadata_creation_text(K.Keyword, 'night'),
])
translated_descriptive = descriptive.translate_descriptive_metadata()
assert openmeta.METADATA_DESCRIPTIVE_TRANSLATION_CONTRACT_VERSION == 1
assert translated_descriptive.entry_count == descriptive.entry_count + 5
assert descriptive.entry_count == 4

oversized = openmeta.create_metadata([
    openmeta.metadata_creation_text(K.Title, 'x' * 65),
])
try:
    oversized.translate_descriptive_metadata()
except ValueError as exc:
    assert 'value_too_long for dc_title' in str(exc)
else:
    raise AssertionError('oversized IPTC title translation was accepted')

import tempfile
from pathlib import Path

with tempfile.TemporaryDirectory() as temporary:
    location_path = Path(temporary) / 'location.jpg'
    xml = b'''<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">
<rdf:Description xmlns:p=\"http://ns.adobe.com/photoshop/1.0/\"
xmlns:i=\"http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/\">
<p:City>Kyoto</p:City><i:Location>Garden</i:Location><p:State>Kyoto</p:State>
<p:Country>Japan</p:Country><i:CountryCode>JP</i:CountryCode>
</rdf:Description></rdf:RDF>'''
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    location_path.write_bytes(bytes.fromhex('ffd8ffe1') +
        (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    location = openmeta.read(str(location_path))
    clean = location.translate_location_metadata()
    assert clean.entry_count == location.entry_count
    translated_location = location.translate_location_metadata(
        source_mode=openmeta.MetadataDescriptiveTranslationSourceMode.All)
    assert openmeta.METADATA_LOCATION_TRANSLATION_CONTRACT_VERSION == 1
    assert translated_location.entry_count == location.entry_count + 5
    native_packet, _ = translated_location.dump_xmp_portable(
        include_existing_xmp=False, include_exif=False, include_iptc=True)
    assert b'Kyoto' in native_packet and b'Garden' in native_packet
    assert b'Japan' in native_packet and b'>JP<' in native_packet
    try:
        location.translate_location_metadata(
            source_mode=openmeta.MetadataDescriptiveTranslationSourceMode.All,
            max_added_entries=4)
    except ValueError as exc:
        assert 'entry_limit_exceeded' in str(exc)
    else:
        raise AssertionError('location entry limit was ignored')
    del location

with tempfile.TemporaryDirectory() as temporary:
    editorial_path = Path(temporary) / 'editorial.jpg'
    xml = b'''<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">
<rdf:Description xmlns:p=\"http://ns.adobe.com/photoshop/1.0/\">
<p:Headline>Garden opens</p:Headline><p:Instructions>Contact the editor</p:Instructions>
<p:TransmissionReference>JOB-42</p:TransmissionReference>
</rdf:Description></rdf:RDF>'''
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    editorial_path.write_bytes(bytes.fromhex('ffd8ffe1') +
        (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    editorial = openmeta.read(str(editorial_path))
    original_count = editorial.entry_count
    assert editorial.translate_editorial_metadata().entry_count == original_count
    translated_editorial = editorial.translate_editorial_metadata(
        source_mode=openmeta.MetadataDescriptiveTranslationSourceMode.All)
    assert openmeta.METADATA_EDITORIAL_TRANSLATION_CONTRACT_VERSION == 1
    assert openmeta.METADATA_EDITORIAL_TRANSLATION_MAX_ADDED_ENTRIES == 4
    assert translated_editorial.entry_count == original_count + 3
    native_packet, _ = translated_editorial.dump_xmp_portable(
        include_existing_xmp=False, include_exif=False, include_iptc=True)
    assert b'Garden opens' in native_packet and b'Contact the editor' in native_packet
    assert b'JOB-42' in native_packet
    assert editorial.entry_count == original_count
    for selected in range(3):
        one = editorial.translate_editorial_metadata(
            source_mode=openmeta.MetadataDescriptiveTranslationSourceMode.All,
            headline_to_iptc=selected == 0, instructions_to_iptc=selected == 1,
            transmission_reference_to_iptc=selected == 2)
        assert one.entry_count == original_count + 1
        packet, _ = one.dump_xmp_portable(
            include_existing_xmp=False, include_exif=False, include_iptc=True)
        for index, value in enumerate((b'Garden opens', b'Contact the editor', b'JOB-42')):
            assert (value in packet) == (index == selected)
    try:
        editorial.translate_editorial_metadata(
            source_mode=openmeta.MetadataDescriptiveTranslationSourceMode.All,
            max_added_entries=2)
    except ValueError as exc:
        assert 'entry_limit_exceeded' in str(exc)
    else:
        raise AssertionError('editorial entry limit was ignored')
    assert editorial.entry_count == original_count
    del editorial
    xml = xml.replace(b'JOB-42', b'R' * 33)
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    oversized_editorial_path = Path(temporary) / 'oversized_editorial.jpg'
    oversized_editorial_path.write_bytes(bytes.fromhex('ffd8ffe1') +
        (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    oversized_editorial = openmeta.read(str(oversized_editorial_path))
    try:
        oversized_editorial.translate_editorial_metadata(
            source_mode=openmeta.MetadataDescriptiveTranslationSourceMode.All)
    except ValueError as exc:
        assert 'value_too_long for photoshop_transmission_reference' in str(exc)
    else:
        raise AssertionError('oversized editorial identifier was accepted')
    del oversized_editorial

with tempfile.TemporaryDirectory() as temporary:
    batch_path = Path(temporary) / 'iptc.jpg'
    xml = b'''<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">
<rdf:Description xmlns:p=\"http://ns.adobe.com/photoshop/1.0/\"
xmlns:dc=\"http://purl.org/dc/elements/1.1/\"
xmlns:i=\"http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/\">
<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">Title</rdf:li></rdf:Alt></dc:title>
<dc:description><rdf:Alt><rdf:li xml:lang=\"x-default\">Caption</rdf:li></rdf:Alt></dc:description>
<dc:rights><rdf:Alt><rdf:li xml:lang=\"x-default\">Copyright</rdf:li></rdf:Alt></dc:rights>
<dc:creator><rdf:Seq><rdf:li>Alice</rdf:li></rdf:Seq></dc:creator>
<dc:subject><rdf:Bag><rdf:li>Garden</rdf:li></rdf:Bag></dc:subject>
<p:Credit>Credit</p:Credit><p:Source>Source</p:Source>
<p:City>Kyoto</p:City><i:Location>Garden</i:Location><p:State>Kyoto</p:State>
<p:Country>Japan</p:Country><i:CountryCode>JP</i:CountryCode>
<p:Headline>Garden opens</p:Headline><p:Instructions>Contact editor</p:Instructions>
<p:TransmissionReference>JOB-42</p:TransmissionReference>
<p:AuthorsPosition>Photographer</p:AuthorsPosition><p:CaptionWriter>Editor</p:CaptionWriter>
<p:Category>ART</p:Category><p:Urgency>5</p:Urgency>
<p:SupplementalCategories><rdf:Bag><rdf:li>Painting</rdf:li><rdf:li>Gallery</rdf:li></rdf:Bag></p:SupplementalCategories>
</rdf:Description></rdf:RDF>'''
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    batch_path.write_bytes(bytes.fromhex('ffd8ffe1') +
        (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    batch = openmeta.read(str(batch_path))
    count = batch.entry_count
    assert batch.translate_iptc_metadata().entry_count == count
    translated = batch.translate_iptc_metadata(
        source_mode=openmeta.MetadataDescriptiveTranslationSourceMode.All)
    assert openmeta.METADATA_IPTC_TRANSLATION_CONTRACT_VERSION == 1
    assert openmeta.METADATA_IPTC_TRANSLATION_MAX_ADDED_ENTRIES == 1025
    assert translated.entry_count == count + 21
    assert batch.entry_count == count
    native, _ = translated.dump_xmp_portable(
        include_existing_xmp=False, include_exif=False, include_iptc=True)
    assert b'Photographer' in native and b'Editor' in native and b'ART' in native
    assert b'Painting' in native and b'Gallery' in native
    assert b'<photoshop:Urgency>5</photoshop:Urgency>' in native
    assert translated.translate_iptc_metadata(
        source_mode=openmeta.MetadataDescriptiveTranslationSourceMode.All).entry_count == count + 21
    flags = ('title_to_iptc_object_name', 'description_to_iptc_caption',
        'creators_to_iptc_bylines', 'keywords_to_iptc_keywords',
        'copyright_to_iptc_copyright', 'credit_to_iptc_credit', 'source_to_iptc_source',
        'city_to_iptc', 'sublocation_to_iptc', 'state_to_iptc', 'country_to_iptc',
        'country_code_to_iptc', 'headline_to_iptc', 'instructions_to_iptc',
        'transmission_reference_to_iptc', 'authors_position_to_iptc',
        'caption_writer_to_iptc', 'category_to_iptc', 'supplemental_categories_to_iptc',
        'urgency_to_iptc')
    for selected in flags:
        one = batch.translate_iptc_metadata(
            source_mode=openmeta.MetadataDescriptiveTranslationSourceMode.All,
            **{flag: flag == selected for flag in flags})
        assert one.entry_count == count + (2 if selected == 'supplemental_categories_to_iptc' else 1), selected
    try:
        batch.translate_iptc_metadata(
            source_mode=openmeta.MetadataDescriptiveTranslationSourceMode.All,
            max_added_entries=20)
    except ValueError as exc:
        assert 'entry_limit_exceeded' in str(exc)
    else:
        raise AssertionError('combined IPTC entry limit was ignored')
    xml = xml.replace(b'<p:Urgency>5</p:Urgency>', b'<p:Urgency>9</p:Urgency>')
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    invalid_batch_path = Path(temporary) / 'invalid_iptc.jpg'
    invalid_batch_path.write_bytes(bytes.fromhex('ffd8ffe1') +
        (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    invalid = openmeta.read(str(invalid_batch_path))
    try:
        invalid.translate_iptc_metadata(source_mode=openmeta.MetadataDescriptiveTranslationSourceMode.All)
    except ValueError as exc:
        assert 'invalid_source_value for photoshop_urgency' in str(exc)
    else:
        raise AssertionError('invalid priority was accepted')
    assert batch.entry_count == count
    del batch, invalid

with tempfile.TemporaryDirectory() as temporary:
    native_path = Path(temporary) / 'native_iptc.jpg'
    fields = [
        ('title', 5, 'Café'), ('description', 120, 'Caption'),
        ('creators', 80, 'Alice'), ('keywords', 25, '京都'),
        ('copyright', 116, 'Copyright'), ('credit', 110, 'Credit'),
        ('source', 115, 'Source'), ('city', 90, 'Kyoto'),
        ('sublocation', 92, 'Garden'), ('state', 95, 'Kyoto'),
        ('country', 101, 'Japan'), ('country_code', 100, 'JP'),
        ('headline', 105, 'Garden opens'), ('instructions', 40, 'Contact editor'),
        ('transmission_reference', 103, 'JOB-42'),
        ('authors_position', 85, 'Photographer'), ('caption_writer', 122, 'Editor'),
        ('category', 15, 'ART'), ('supplemental_categories', 20, 'Painting'),
        ('urgency', 10, '5'),
    ]
    def iim(record, dataset, value):
        return bytes([28, record, dataset]) + len(value).to_bytes(2, 'big') + value
    def write_iptc_jpeg(payload, output_path=native_path):
        resource = (b'8BIM' + bytes.fromhex('04040000') +
            len(payload).to_bytes(4, 'big') + payload + bytes(len(payload) % 2))
        app13 = b'Photoshop 3.0' + bytes([0]) + resource
        output_path.write_bytes(bytes.fromhex('ffd8ffed') +
            (len(app13) + 2).to_bytes(2, 'big') + app13 + bytes.fromhex('ffd9'))
    native_bytes = b''.join(iim(2, ds, value.encode('utf-8')) for _, ds, value in fields)
    native_bytes += iim(2, 80, b'Bob') + iim(2, 25, '京都'.encode('utf-8')) + iim(2, 20, b'Gallery')
    write_iptc_jpeg(iim(1, 90, bytes.fromhex('1b2547')) + native_bytes)
    native = openmeta.read(str(native_path))
    native_count = native.entry_count
    materialized = native.translate_iptc_to_xmp()
    assert materialized.entry_count == native_count + 23
    assert native.entry_count == native_count
    assert native.translate_iptc_to_xmp(
        source_mode=openmeta.MetadataDescriptiveTranslationSourceMode.DirtyOnly).entry_count == native_count
    assert openmeta.METADATA_IPTC_TO_XMP_CONTRACT_VERSION == 1
    assert openmeta.METADATA_IPTC_TO_XMP_MAX_SOURCE_PROPERTIES == 1024
    assert openmeta.METADATA_IPTC_TO_XMP_MAX_ADDED_ENTRIES == 1024
    assert openmeta.METADATA_IPTC_TO_XMP_MAX_OPERATIONS == 4096
    assert openmeta.METADATA_IPTC_TO_XMP_MAX_TOTAL_TEXT_BYTES == 8 * 1024 * 1024
    assert openmeta.metadata_iptc_to_xmp_status_name(
        openmeta.MetadataIptcToXmpStatus.SourceEncodingConflict) == 'source_encoding_conflict'
    packet, _ = materialized.dump_xmp_portable(include_exif=False, include_iptc=False, include_existing_xmp=True)
    assert 'Café'.encode('utf-8') in packet and packet.count('京都'.encode('utf-8')) == 2
    assert b'Alice' in packet and b'Bob' in packet and b'Gallery' in packet
    repeated = materialized.translate_iptc_to_xmp()
    assert repeated.entry_count == materialized.entry_count
    assert repeated.dump_xmp_portable(include_exif=False, include_iptc=False, include_existing_xmp=True)[0] == packet
    for selected, _, _ in fields:
        one = native.translate_iptc_to_xmp(**{name: name == selected for name, _, _ in fields})
        assert one.entry_count == native_count + (2 if selected in ('creators', 'keywords', 'supplemental_categories') else 1)
    conflicting = materialized.edit_metadata([
        openmeta.metadata_edit_set(openmeta.metadata_creation_text(K.Title, 'Changed'))])
    try:
        conflicting.translate_iptc_to_xmp()
    except ValueError as exc:
        assert 'destination_conflict for dc_title' in str(exc)
    else:
        raise AssertionError('IPTC destination conflict was ignored')
    preserved = conflicting.translate_iptc_to_xmp(
        conflict_policy=openmeta.MetadataIptcToXmpConflictPolicy.PreserveExisting)
    assert b'Changed' in preserved.dump_xmp_portable(include_exif=False, include_iptc=False, include_existing_xmp=True)[0]
    replaced = conflicting.translate_iptc_to_xmp(
        conflict_policy=openmeta.MetadataIptcToXmpConflictPolicy.ReplaceExisting)
    assert replaced.dump_xmp_portable(include_exif=False, include_iptc=False, include_existing_xmp=True)[0] == packet
    try:
        native.translate_iptc_to_xmp(max_added_entries=22)
    except ValueError as exc:
        assert 'entry_limit_exceeded' in str(exc)
    else:
        raise AssertionError('IPTC to XMP entry limit was ignored')
    undeclared_path = Path(temporary) / 'native_iptc_undeclared.jpg'
    write_iptc_jpeg(native_bytes, undeclared_path)
    undeclared = openmeta.read(str(undeclared_path))
    try:
        undeclared.translate_iptc_to_xmp()
    except ValueError as exc:
        assert 'source_encoding_conflict' in str(exc)
    else:
        raise AssertionError('undeclared non-ASCII IPTC was guessed')
    assert native.entry_count == native_count
    del native, undeclared

with tempfile.TemporaryDirectory() as temporary:
    native_path = Path(temporary) / 'native_iptc_dates.jpg'
    deletion_path = Path(temporary) / 'native_iptc_deletion_source.jpg'
    def date_dataset(tag, value):
        data = value.encode('ascii')
        return bytes([28, 2, tag]) + len(data).to_bytes(2, 'big') + data
    def native_dates(fields, fixture_path):
        payload = b''.join(date_dataset(tag, value) for tag, value in fields)
        resource = (b'8BIM' + bytes.fromhex('04040000') +
            len(payload).to_bytes(4, 'big') + payload + bytes(len(payload) % 2))
        app13 = b'Photoshop 3.0' + bytes([0]) + resource
        fixture_path.write_bytes(bytes.fromhex('ffd8ffed') +
            (len(app13) + 2).to_bytes(2, 'big') + app13 + bytes.fromhex('ffd9'))
        return openmeta.read(str(fixture_path))
    def date_packet(document):
        return document.dump_xmp_portable(include_existing_xmp=True,
            include_iptc=False, include_exif=False)[0]
    native = native_dates([(55, '20240229'), (60, '235959-0000'),
        (62, '20261016'), (63, '123456+0545')], native_path)
    count = native.entry_count
    translated = native.translate_iptc_dates_to_xmp()
    packet = date_packet(translated)
    assert b'<photoshop:DateCreated>2024-02-29T23:59:59-00:00</photoshop:DateCreated>' in packet
    assert b'<xmp:CreateDate>2026-10-16T12:34:56+05:45</xmp:CreateDate>' in packet
    assert native.entry_count == count and translated.entry_count == count + 2
    # Removing the final native fields must clear the carrier, not restore its opaque bytes.
    deletion_source = native_dates([(62, '20261016'), (63, '123456+0545')], deletion_path)
    # Personal filtering requires a decision on a destination-only byline.
    # GPS filtering leaves IPTC alone.
    target = Path(temporary) / 'byline.jpg'
    native_dates([(80, 'Previous author')], target)
    donor = openmeta.create_metadata([
        openmeta.metadata_creation_text(K.Title, 'Other image'),
    ]).build_transfer_source_snapshot()
    for personal in (False, True):
        policy = openmeta.TransferProjectionOptions()
        policy.omit_gps = not personal
        policy.omit_personal = personal
        edit = openmeta.unsafe_transfer_snapshot_probe(
            donor, target_format=openmeta.TransferTargetFormat.Jpeg,
            include_exif_app1=False, include_xmp_app1=False, include_icc_app2=False,
            include_iptc_app13=True, edit_target_path='memory_iptc.jpg',
            target_bytes=target.read_bytes(), include_edited_bytes=True,
            projection=policy)
        assert edit['prepare_status'] == openmeta.TransferStatus.Ok, edit
        assert not edit['require_jpeg_exif_action'], edit
        assert not edit['require_jpeg_xmp_action'], edit
        assert edit['require_jpeg_iptc_action'] is personal, edit
        if personal:
            assert edit['edit_plan_status'] == openmeta.TransferStatus.Unsupported, edit
            assert 'destination IPTC' in edit['edit_plan_message'], edit
            assert not edit['edited_bytes'], edit
            policy.jpeg_remove_missing_iptc = True
            allowed = openmeta.unsafe_transfer_snapshot_probe(
                donor, target_format=openmeta.TransferTargetFormat.Jpeg,
                include_exif_app1=False, include_xmp_app1=False, include_icc_app2=False,
                include_iptc_app13=True, edit_target_path='memory_iptc.jpg',
                target_bytes=target.read_bytes(), include_edited_bytes=True,
                projection=policy)
            assert allowed['remove_existing_iptc'], allowed
            assert allowed['edit_apply_status'] == openmeta.TransferStatus.Ok, allowed
            assert bytes(allowed['edited_bytes']) == bytes.fromhex('ffd8ffd9'), allowed
        else:
            assert edit['edit_apply_status'] == openmeta.TransferStatus.Ok, edit
            assert bytes(edit['edited_bytes']) == target.read_bytes(), edit
    deleted_dates = deletion_source.translate_iptc_dates_to_xmp().edit_metadata([
        openmeta.metadata_edit_remove_all(K.CreateDate),
    ]).translate_creation_dates(
        create_date_to_exif_digitized=False,
        date_time_original_to_exif_original=False,
        conflict_policy=openmeta.MetadataDateTranslationConflictPolicy.ReplaceExisting)
    for enabled in [True, False]:
        removed = openmeta.unsafe_transfer_snapshot_probe(
            deleted_dates.build_transfer_source_snapshot(),
            target_format=openmeta.TransferTargetFormat.Jpeg,
            include_exif_app1=False, include_xmp_app1=False, include_icc_app2=False,
            include_iptc_app13=enabled, edit_target_path='memory_iptc.jpg',
            target_bytes=deletion_path.read_bytes(), include_edited_bytes=True)
        assert removed['prepare_status'] == openmeta.TransferStatus.Ok, removed
        assert removed['remove_existing_iptc'] is enabled, removed
        assert not removed['remove_existing_exif'], removed
        assert not removed['remove_existing_xmp'], removed
        assert not removed['remove_existing_icc'], removed
        assert removed['edit_apply_status'] == openmeta.TransferStatus.Ok, removed
        if enabled:
            assert removed['blocks'] == [], removed
            assert bytes(removed['edited_bytes']) == bytes.fromhex('ffd8ffd9'), removed
        else:
            assert bytes(removed['edited_bytes']) == deletion_path.read_bytes(), removed
    assert native.translate_iptc_dates_to_xmp(created=False).entry_count == count + 1
    assert native.translate_iptc_dates_to_xmp(digital_creation=False).entry_count == count + 1
    assert native.translate_iptc_dates_to_xmp(created=False, digital_creation=False).entry_count == count
    assert native.translate_iptc_dates_to_xmp(
        source_mode=openmeta.MetadataDateTranslationSourceMode.DirtyOnly).entry_count == count
    assert date_packet(translated.translate_iptc_dates_to_xmp()) == packet
    assert openmeta.METADATA_IPTC_DATE_TO_XMP_CONTRACT_VERSION == 1
    assert openmeta.METADATA_IPTC_DATE_TO_XMP_MAX_SOURCE_PROPERTIES == 1024
    assert openmeta.METADATA_IPTC_DATE_TO_XMP_MAX_ADDED_ENTRIES == 2
    assert openmeta.METADATA_IPTC_DATE_TO_XMP_MAX_OPERATIONS == 2
    assert openmeta.METADATA_IPTC_DATE_TO_XMP_MAX_TOTAL_TEXT_BYTES == 8192
    assert openmeta.metadata_iptc_date_to_xmp_status_name(
        openmeta.MetadataIptcDateToXmpStatus.IncompleteSource) == 'incomplete_source'
    conflicting = translated.edit_metadata([
        openmeta.metadata_edit_set(openmeta.metadata_creation_text(K.CreateDate, '2025-01-01'))])
    try:
        conflicting.translate_iptc_dates_to_xmp()
    except ValueError as exc:
        assert 'destination_conflict for xmp_create_date' in str(exc)
    else:
        raise AssertionError('native IPTC date conflict was ignored')
    assert b'2025-01-01' in date_packet(conflicting.translate_iptc_dates_to_xmp(
        conflict_policy=openmeta.MetadataIptcToXmpConflictPolicy.PreserveExisting))
    assert date_packet(conflicting.translate_iptc_dates_to_xmp(
        conflict_policy=openmeta.MetadataIptcToXmpConflictPolicy.ReplaceExisting)) == packet
    for options, status in [({'max_added_entries': 1}, 'entry_limit_exceeded'),
                            ({'max_operations': 1}, 'operation_limit_exceeded'),
                            ({'max_source_properties': 3}, 'source_limit_exceeded'),
                            ({'max_total_text_bytes': 1}, 'source_limit_exceeded')]:
        try:
            native.translate_iptc_dates_to_xmp(**options)
        except ValueError as exc:
            assert status in str(exc)
        else:
            raise AssertionError('native IPTC date limit was ignored')
    partial_path = Path(temporary) / 'native_iptc_partial.jpg'
    partial = native_dates([(55, '18610000'), (62, '20261000')], partial_path).translate_iptc_dates_to_xmp()
    assert b'<photoshop:DateCreated>1861</photoshop:DateCreated>' in date_packet(partial)
    assert b'<xmp:CreateDate>2026-10</xmp:CreateDate>' in date_packet(partial)
    partial_count = partial.entry_count
    try:
        partial.translate_creation_dates()
    except ValueError as exc:
        assert 'unsupported_precision for xmp_create_date' in str(exc)
    else:
        raise AssertionError('partial date invented EXIF time')
    assert partial.entry_count == partial_count
    roundtripped_partial = partial.translate_creation_dates(
        create_date_to_exif_digitized=False,
        date_time_original_to_exif_original=False)
    assert roundtripped_partial.entry_count == partial_count
    assert date_packet(roundtripped_partial) == date_packet(partial)
    for value in ['0001', '9999-12']:
        authored_partial = openmeta.create_metadata([
            openmeta.metadata_creation_text(K.CreateDate, value)])
        projected_partial = authored_partial.translate_creation_dates(
            create_date_to_exif_digitized=False,
            date_time_original_to_exif_original=False)
        assert projected_partial.entry_count == authored_partial.entry_count + 1
    unzoned_path = Path(temporary) / 'native_iptc_unzoned.jpg'
    unzoned = native_dates([(55, '20190529'), (60, '211240'), (62, '20190529')], unzoned_path)
    unzoned_packet = date_packet(unzoned.translate_iptc_dates_to_xmp())
    assert b'<photoshop:DateCreated>2019-05-29T21:12:40</photoshop:DateCreated>' in unzoned_packet
    assert b'<xmp:CreateDate>2019-05-29</xmp:CreateDate>' in unzoned_packet
    for fixture_index, (fields, status) in enumerate([([(55, '20230229')], 'invalid_date_time'),
                           ([(60, '211240')], 'incomplete_source'),
                           ([(55, '20260000'), (60, '211240')], 'unsupported_precision')]):
        bad_path = Path(temporary) / f'native_iptc_invalid_{fixture_index}.jpg'
        bad = native_dates(fields, bad_path)
        initial_count = bad.entry_count
        try:
            bad.translate_iptc_dates_to_xmp()
        except ValueError as exc:
            assert status in str(exc)
        else:
            raise AssertionError('invalid native IPTC date was accepted')
        assert bad.entry_count == initial_count
    del native, deletion_source, bad, unzoned

with tempfile.TemporaryDirectory() as temporary:
    gps_path = Path(temporary) / 'gps.jpg'
    xml = b'''<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">
<rdf:Description xmlns:e=\"http://ns.adobe.com/exif/1.0/\">
<e:GPSLatitude>35,48.125N</e:GPSLatitude><e:GPSLongitude>139,34,55.25W</e:GPSLongitude>
<e:GPSAltitude>2469/20</e:GPSAltitude><e:GPSAltitudeRef>1</e:GPSAltitudeRef>
</rdf:Description></rdf:RDF>'''
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    gps_path.write_bytes(bytes.fromhex('ffd8ffe1') +
        (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    gps = openmeta.read(str(gps_path))
    count = gps.entry_count
    assert openmeta.METADATA_GPS_TRANSLATION_CONTRACT_VERSION == 2
    assert openmeta.METADATA_GPS_TRANSLATION_MAX_ADDED_ENTRIES == 7
    assert gps.translate_gps_metadata().entry_count == count
    translated = gps.translate_gps_metadata(source_mode=openmeta.MetadataGpsTranslationSourceMode.All)
    assert translated.entry_count == count + 7
    native, _ = translated.dump_xmp_portable(include_existing_xmp=False, include_iptc=False)
    assert b'<exif:GPSLatitude>35,48.125N</exif:GPSLatitude>' in native
    assert b'<exif:GPSVersionID>2.3.0.0</exif:GPSVersionID>' in native
    assert translated.translate_gps_metadata(
        source_mode=openmeta.MetadataGpsTranslationSourceMode.All).entry_count == count + 7
    for selected in ('latitude_to_exif', 'longitude_to_exif', 'altitude_to_exif'):
        one = gps.translate_gps_metadata(source_mode=openmeta.MetadataGpsTranslationSourceMode.All,
            **{name: name == selected for name in ('latitude_to_exif', 'longitude_to_exif', 'altitude_to_exif')})
        assert one.entry_count == count + 3
    try:
        gps.translate_gps_metadata(source_mode=openmeta.MetadataGpsTranslationSourceMode.All,
            max_added_entries=6)
    except ValueError as exc:
        assert 'entry_limit_exceeded' in str(exc)
    else:
        raise AssertionError('GPS version was omitted from entry accounting')
    xml = xml.replace(b'35,48.125N', b'91,0N')
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    invalid_gps_path = Path(temporary) / 'invalid_gps.jpg'
    invalid_gps_path.write_bytes(bytes.fromhex('ffd8ffe1') +
        (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    invalid = openmeta.read(str(invalid_gps_path))
    try:
        invalid.translate_gps_metadata(source_mode=openmeta.MetadataGpsTranslationSourceMode.All)
    except ValueError as exc:
        assert 'value_out_of_range for exif_gps_latitude' in str(exc)
    else:
        raise AssertionError('invalid GPS latitude accepted')
    assert gps.entry_count == count
    del gps, invalid

with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary) / 'structured.jpg'
    xml = b'''<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">
<rdf:Description xmlns:l=\"http://iptc.org/std/Iptc4xmpExt/2008-02-29/\">
<l:LocationShown><rdf:Bag><rdf:li rdf:parseType=\"Resource\">
<l:City>Kyoto</l:City><l:Sublocation>Garden</l:Sublocation><l:ProvinceState>Kyoto</l:ProvinceState>
<l:CountryName>Japan</l:CountryName><l:CountryCode>JPN</l:CountryCode></rdf:li>
<rdf:li rdf:parseType=\"Resource\"><l:City>Osaka</l:City></rdf:li></rdf:Bag></l:LocationShown>
<l:LocationCreated rdf:parseType=\"Resource\"><l:City>Nara</l:City></l:LocationCreated>
</rdf:Description></rdf:RDF>'''
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') +
        packet + bytes.fromhex('ffd9'))
    document = openmeta.read(str(path))
    count = document.entry_count
    assert openmeta.METADATA_STRUCTURED_LOCATION_TRANSLATION_CONTRACT_VERSION == 1
    assert openmeta.METADATA_STRUCTURED_LOCATION_TRANSLATION_MAX_ADDED_ENTRIES == 11
    mode = openmeta.MetadataDescriptiveTranslationSourceMode.All
    try:
        document.translate_structured_location_metadata(source_mode=mode)
    except ValueError as exc:
        assert 'ambiguous_location' in str(exc)
    else:
        raise AssertionError('multiple structured locations silently selected')
    assert document.translate_structured_location_metadata(location_index=1).entry_count == count
    translated = document.translate_structured_location_metadata(location_index=1, source_mode=mode)
    assert translated.entry_count == count + 10
    assert translated.translate_structured_location_metadata(location_index=1, source_mode=mode).entry_count == count + 10
    payload, _ = translated.dump_xmp_portable()
    assert b'<photoshop:City>Kyoto</photoshop:City>' in payload
    for selected in ('city', 'sublocation', 'state', 'country', 'country_code'):
        one = document.translate_structured_location_metadata(location_index=1, source_mode=mode,
            **{name: name == selected for name in ('city', 'sublocation', 'state', 'country', 'country_code')})
        assert one.entry_count == count + 2
    created = document.translate_structured_location_metadata(
        location_kind=openmeta.MetadataStructuredLocationKind.Created, source_mode=mode)
    payload, _ = created.dump_xmp_portable()
    assert b'<photoshop:City>Nara</photoshop:City>' in payload
    try:
        document.translate_structured_location_metadata(location_index=9, source_mode=mode)
    except ValueError as exc:
        assert 'location_not_found' in str(exc)
    else:
        raise AssertionError('missing location index accepted')
    assert document.entry_count == count
    del document

with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary) / 'gps_navigation.jpg'
    xml = b'''<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">
<rdf:Description xmlns:e=\"http://ns.adobe.com/exif/1.0/\">
<e:GPSTimeStamp>2024-03-01T00:30:12.125+01:00</e:GPSTimeStamp>
<e:GPSSpeedRef>knots</e:GPSSpeedRef><e:GPSSpeed>12345/100</e:GPSSpeed>
<e:GPSTrackRef>True North</e:GPSTrackRef><e:GPSTrack>359.99</e:GPSTrack>
<e:GPSImgDirectionRef>M</e:GPSImgDirectionRef><e:GPSImgDirection>45.5</e:GPSImgDirection>
</rdf:Description></rdf:RDF>'''
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    document = openmeta.read(str(path))
    count = document.entry_count
    assert openmeta.METADATA_GPS_NAVIGATION_TRANSLATION_CONTRACT_VERSION == 2
    assert openmeta.METADATA_GPS_NAVIGATION_TRANSLATION_MAX_ADDED_ENTRIES == 9
    assert openmeta.METADATA_GPS_NAVIGATION_TRANSLATION_MAX_TOTAL_TEXT_BYTES == 896
    assert document.translate_gps_navigation_metadata().entry_count == count
    mode = openmeta.MetadataGpsTranslationSourceMode.All
    translated = document.translate_gps_navigation_metadata(source_mode=mode)
    assert translated.entry_count == count + 9
    assert translated.translate_gps_navigation_metadata(source_mode=mode).entry_count == count + 9
    payload, _ = translated.dump_xmp_portable()
    assert b'2024-02-29T23:30:12.125Z' in payload
    for selected in ('timestamp_to_exif', 'speed_to_exif', 'track_to_exif', 'image_direction_to_exif'):
        one = document.translate_gps_navigation_metadata(source_mode=mode,
            **{name: name == selected for name in ('timestamp_to_exif', 'speed_to_exif', 'track_to_exif', 'image_direction_to_exif')})
        assert one.entry_count == count + 3
    try:
        document.translate_gps_navigation_metadata(source_mode=mode, max_added_entries=8)
    except ValueError as exc:
        assert 'entry_limit_exceeded' in str(exc)
    else:
        raise AssertionError('GPS navigation addition budget ignored')
    assert document.entry_count == count
    del document

with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary) / 'gps_destination.jpg'
    xml = b'''<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">
<rdf:Description xmlns:e=\"http://ns.adobe.com/exif/1.0/\">
<e:GPSDestLatitude>35,48.125S</e:GPSDestLatitude>
<e:GPSDestLongitude>139,34,55.25E</e:GPSDestLongitude>
<e:GPSDestBearingRef>T</e:GPSDestBearingRef><e:GPSDestBearing>359.99</e:GPSDestBearing>
<e:GPSDestDistanceRef>Nautical miles</e:GPSDestDistanceRef><e:GPSDestDistance>12345/100</e:GPSDestDistance>
</rdf:Description></rdf:RDF>'''
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    document = openmeta.read(str(path))
    count = document.entry_count
    assert openmeta.METADATA_GPS_DESTINATION_TRANSLATION_CONTRACT_VERSION == 2
    assert openmeta.METADATA_GPS_DESTINATION_TRANSLATION_MAX_ADDED_ENTRIES == 9
    assert openmeta.METADATA_GPS_DESTINATION_TRANSLATION_MAX_TOTAL_TEXT_BYTES == 768
    assert document.translate_gps_destination_metadata().entry_count == count
    mode = openmeta.MetadataGpsTranslationSourceMode.All
    translated = document.translate_gps_destination_metadata(source_mode=mode)
    assert translated.entry_count == count + 9
    assert translated.translate_gps_destination_metadata(source_mode=mode).entry_count == count + 9
    payload, _ = translated.dump_xmp_portable()
    assert b'<exif:GPSDestDistanceRef>Nautical miles</exif:GPSDestDistanceRef>' in payload
    for selected in ('latitude_to_exif', 'longitude_to_exif', 'bearing_to_exif', 'distance_to_exif'):
        one = document.translate_gps_destination_metadata(source_mode=mode,
            **{name: name == selected for name in ('latitude_to_exif', 'longitude_to_exif', 'bearing_to_exif', 'distance_to_exif')})
        assert one.entry_count == count + 3
    try:
        document.translate_gps_destination_metadata(source_mode=mode, max_added_entries=8)
    except ValueError as exc:
        assert 'entry_limit_exceeded' in str(exc)
    else:
        raise AssertionError('GPS destination addition budget ignored')
    assert document.entry_count == count
    del document

with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary) / 'gps_quality.jpg'
    xml = b'''<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">
<rdf:Description xmlns:e=\"http://ns.adobe.com/exif/1.0/\">
<e:GPSStatus>V</e:GPSStatus><e:GPSMeasureMode>3</e:GPSMeasureMode><e:GPSDOP>1.25</e:GPSDOP>
<e:GPSDifferential>1</e:GPSDifferential><e:GPSHPositioningError>4.5</e:GPSHPositioningError>
</rdf:Description></rdf:RDF>'''
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    document = openmeta.read(str(path))
    count = document.entry_count
    assert openmeta.METADATA_GPS_QUALITY_TRANSLATION_CONTRACT_VERSION == 2
    assert openmeta.METADATA_GPS_QUALITY_TRANSLATION_MAX_ADDED_ENTRIES == 6
    assert openmeta.METADATA_GPS_QUALITY_TRANSLATION_MAX_TOTAL_TEXT_BYTES == 640
    assert document.translate_gps_quality_metadata().entry_count == count
    mode = openmeta.MetadataGpsTranslationSourceMode.All
    translated = document.translate_gps_quality_metadata(source_mode=mode)
    assert translated.entry_count == count + 6
    assert translated.translate_gps_quality_metadata(source_mode=mode).entry_count == count + 6
    payload, _ = translated.dump_xmp_portable()
    assert b'<exif:GPSStatus>Measurement Void</exif:GPSStatus>' in payload
    for selected in ('status_to_exif', 'measure_mode_to_exif', 'dop_to_exif', 'differential_to_exif', 'horizontal_error_to_exif'):
        one = document.translate_gps_quality_metadata(source_mode=mode,
            **{name: name == selected for name in ('status_to_exif', 'measure_mode_to_exif', 'dop_to_exif', 'differential_to_exif', 'horizontal_error_to_exif')})
        assert one.entry_count == count + 2
    try:
        document.translate_gps_quality_metadata(source_mode=mode, max_added_entries=5)
    except ValueError as exc:
        assert 'entry_limit_exceeded' in str(exc)
    else:
        raise AssertionError('GPS quality addition budget ignored')
    assert document.entry_count == count
    del document

with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary) / 'gps_text.jpg'
    xml = b'''<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">
<rdf:Description xmlns:e=\"http://ns.adobe.com/exif/1.0/\">
<e:GPSSatellites>04 07 12</e:GPSSatellites><e:GPSMapDatum>WGS-84</e:GPSMapDatum>
<e:GPSProcessingMethod>GPS WLAN</e:GPSProcessingMethod><e:GPSAreaInformation>Tokyo</e:GPSAreaInformation>
</rdf:Description></rdf:RDF>'''
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    document = openmeta.read(str(path))
    count = document.entry_count
    assert openmeta.METADATA_GPS_TEXT_TRANSLATION_CONTRACT_VERSION == 2
    assert openmeta.METADATA_GPS_TEXT_TRANSLATION_MAX_ADDED_ENTRIES == 5
    assert openmeta.METADATA_GPS_TEXT_TRANSLATION_MAX_TOTAL_TEXT_BYTES == 16384
    assert document.translate_gps_text_metadata().entry_count == count
    mode = openmeta.MetadataGpsTranslationSourceMode.All
    translated = document.translate_gps_text_metadata(source_mode=mode)
    assert translated.entry_count == count + 5
    assert translated.translate_gps_text_metadata(source_mode=mode).entry_count == count + 5
    payload, _ = translated.dump_xmp_portable()
    assert b'<exif:GPSProcessingMethod>GPS WLAN</exif:GPSProcessingMethod>' in payload
    for selected in ('satellites_to_exif', 'map_datum_to_exif', 'processing_method_to_exif', 'area_information_to_exif'):
        one = document.translate_gps_text_metadata(source_mode=mode,
            **{name: name == selected for name in ('satellites_to_exif', 'map_datum_to_exif', 'processing_method_to_exif', 'area_information_to_exif')})
        assert one.entry_count == count + 2
    try:
        document.translate_gps_text_metadata(source_mode=mode, max_added_entries=4)
    except ValueError as exc:
        assert 'entry_limit_exceeded' in str(exc)
    else:
        raise AssertionError('GPS text addition budget ignored')
    assert document.entry_count == count
    del document

with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary) / 'capture_locations.jpg'
    setting_names = ('ExposureProgram', 'MeteringMode', 'SensingMethod', 'CustomRendered', 'ExposureMode', 'WhiteBalance', 'SceneCaptureType', 'GainControl', 'Contrast', 'Saturation', 'Sharpness', 'SubjectDistanceRange')
    codes = (3, 5, 2, 1, 2, 1, 3, 4, 2, 1, 2, 3)
    flag_names = ('exposure_program', 'metering_mode', 'sensing_method', 'custom_rendered', 'exposure_mode', 'white_balance', 'scene_capture_type', 'gain_control', 'contrast', 'saturation', 'sharpness', 'subject_distance_range')
    xml = ('<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description xmlns:e=\"http://ns.adobe.com/exif/1.0/\" xmlns:p=\"http://ns.adobe.com/photoshop/1.0/\" xmlns:c=\"http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/\">' + ''.join('<e:' + name + '>' + str(code) + '</e:' + name + '>' for name, code in zip(setting_names, codes)) + '<p:City>Kyoto</p:City><c:Location>Garden</c:Location><p:State>Kyoto</p:State><p:Country>Japan</p:Country><c:CountryCode>JPN</c:CountryCode></rdf:Description></rdf:RDF>').encode()
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    document = openmeta.read(str(path))
    count = document.entry_count
    assert openmeta.METADATA_CAPTURE_SETTINGS_TRANSLATION_CONTRACT_VERSION == 2
    assert document.translate_capture_settings_metadata().entry_count == count
    translated = document.translate_capture_settings_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All)
    assert translated.entry_count == count + 12
    assert translated.translate_capture_settings_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All).entry_count == count + 12
    for selected in flag_names:
        one = document.translate_capture_settings_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All, **{name + '_to_exif': name == selected for name in flag_names})
        assert one.entry_count == count + 1
    payload, _ = translated.dump_xmp_portable()
    for name in setting_names:
        assert ('<exif:' + name + '>').encode() in payload
    assert openmeta.METADATA_LOCATION_CREATION_TRANSLATION_CONTRACT_VERSION == 1
    for kind, root in ((openmeta.MetadataStructuredLocationKind.Shown, b'LocationShown'), (openmeta.MetadataStructuredLocationKind.Created, b'LocationCreated')):
        location = document.translate_location_to_structured_metadata(kind, 1, source_mode=openmeta.MetadataDescriptiveTranslationSourceMode.All)
        assert location.entry_count == count + 5
        payload, _ = location.dump_xmp_portable(include_existing_xmp=True)
        assert b'<Iptc4xmpExt:' + root + b'>' in payload
        assert b'<rdf:Bag>' in payload
        assert b'<Iptc4xmpExt:City>Kyoto</Iptc4xmpExt:City>' in payload
    try:
        document.translate_location_to_structured_metadata()
    except TypeError:
        pass
    else:
        raise AssertionError('structured destination was inferred')
    assert document.entry_count == count
    del document

with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary) / 'capture_rationals.jpg'
    xml = b'<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description xmlns:e=\"http://ns.adobe.com/exif/1.0/\"><e:SubjectDistance>4294967295/3</e:SubjectDistance><e:DigitalZoomRatio>0</e:DigitalZoomRatio><e:ExposureIndex>200</e:ExposureIndex><e:FlashEnergy>7/3</e:FlashEnergy></rdf:Description></rdf:RDF>'
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    document = openmeta.read(str(path))
    count = document.entry_count
    assert openmeta.METADATA_CAPTURE_RATIONAL_TRANSLATION_CONTRACT_VERSION == 2
    assert document.translate_capture_rational_metadata().entry_count == count
    translated = document.translate_capture_rational_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All)
    assert translated.entry_count == count + 4
    flags = ('subject_distance', 'digital_zoom_ratio', 'exposure_index', 'flash_energy')
    for selected in flags:
        one = document.translate_capture_rational_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All, **{name + '_to_exif': name == selected for name in flags})
        assert one.entry_count == count + 1
    assert translated.translate_capture_rational_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All).entry_count == count + 4
    assert document.entry_count == count
    probe = openmeta.unsafe_transfer_snapshot_probe(
        translated.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='capture_rationals.tiff',
        target_bytes=bytes([73, 73, 42, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0]),
        include_edited_bytes=True,
    )
    assert probe['overall_status'] == openmeta.TransferStatus.Ok, probe
    assert probe['tiff_merge_existing_exif'] is True, probe
    native_path = Path(temporary) / 'capture_rationals.tiff'
    native_path.write_bytes(bytes(probe['edited_bytes']))
    clean_native = openmeta.read(str(native_path))
    promoted = clean_native.translate_capture_rational_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All)
    assert promoted.entry_count == clean_native.entry_count
    promoted_probe = openmeta.unsafe_transfer_snapshot_probe(
        promoted.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='capture_rationals.tiff',
        target_bytes=bytes(probe['edited_bytes']),
        include_edited_bytes=True,
    )
    assert promoted_probe['overall_status'] == openmeta.TransferStatus.Ok, promoted_probe
    assert promoted_probe['tiff_merge_existing_exif'] is True, promoted_probe
    del document, clean_native

with tempfile.TemporaryDirectory() as temporary:
    for fixture_index, body in enumerate((b'<e:Flash>95</e:Flash>', b'<e:Flash rdf:parseType=\"Resource\"><e:Fired>True</e:Fired><e:Function>False</e:Function><e:Mode>3</e:Mode><e:RedEyeMode>True</e:RedEyeMode><e:Return>3</e:Return></e:Flash>')):
        path = Path(temporary) / f'flash_{fixture_index}.jpg'
        xml = b'<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description xmlns:e=\"http://ns.adobe.com/exif/1.0/\">' + body + b'</rdf:Description></rdf:RDF>'
        packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
        path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
        document = openmeta.read(str(path))
        count = document.entry_count
        assert openmeta.METADATA_FLASH_TRANSLATION_CONTRACT_VERSION == 2
        assert document.translate_flash_metadata().entry_count == count
        translated = document.translate_flash_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All)
        assert translated.entry_count == count + 1
        assert translated.translate_flash_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All).entry_count == count + 1
        payload, _ = translated.dump_xmp_portable(include_existing_xmp=True, conflict_policy=openmeta.XmpConflictPolicy.ExistingWins)
        packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + payload
        restored_path = Path(temporary) / f'flash_restored_{fixture_index}.jpg'
        restored_path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
        restored = openmeta.read(str(restored_path))
        restored.translate_flash_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All)
        assert document.entry_count == count
    del document, restored

with tempfile.TemporaryDirectory() as temporary:
    for fixture_index, value in enumerate(('1', '25', 'D65', 'Daylight LED', 'Warm white LED', 'Tungsten', 'Cloudy weather', 'Daylight')):
        path = Path(temporary) / f'light_source_{fixture_index}.jpg'
        xml = ('<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description xmlns:e=\"http://ns.adobe.com/exif/1.0/\"><e:LightSource>' + value + '</e:LightSource></rdf:Description></rdf:RDF>').encode()
        packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
        path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
        document = openmeta.read(str(path))
        count = document.entry_count
        assert openmeta.METADATA_LIGHT_SOURCE_TRANSLATION_CONTRACT_VERSION == 1
        assert document.translate_light_source_metadata().entry_count == count
        if value == 'Daylight':
            try:
                document.translate_light_source_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All)
            except ValueError as error:
                assert 'ambiguous_source' in str(error) and 'xmp_light_source' in str(error)
            else:
                raise AssertionError('ambiguous LightSource was inferred')
            continue
        translated = document.translate_light_source_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All)
        assert translated.entry_count == count + 1
        assert translated.translate_light_source_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All).entry_count == count + 1
        payload, _ = translated.dump_xmp_portable(include_existing_xmp=False)
        if value in ('1', '25'):
            assert ('<exif:LightSource>' + value + '</exif:LightSource>').encode() in payload
        packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + payload
        restored_path = Path(temporary) / f'light_source_restored_{fixture_index}.jpg'
        restored_path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
        restored = openmeta.read(str(restored_path))
        assert restored.translate_light_source_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All).entry_count == restored.entry_count + 1
        assert document.entry_count == count
    del document, restored

with tempfile.TemporaryDirectory() as temporary:
    fields = {'PhotographicSensitivity': 65535, 'SensitivityType': 7, 'StandardOutputSensitivity': 4294967295, 'RecommendedExposureIndex': 4294967295, 'ISOSpeed': 4294967295, 'ISOSpeedLatitudeyyy': 100, 'ISOSpeedLatitudezzz': 200}
    for fixture_index, valid in enumerate((True, False)):
        path = Path(temporary) / f'sensitivity_{fixture_index}.jpg'
        fields['RecommendedExposureIndex'] = 4294967295 if valid else 100
        xml = ('<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description xmlns:e=\"http://cipa.jp/exif/1.0/\">' + ''.join('<e:' + key + '>' + str(value) + '</e:' + key + '>' for key, value in fields.items()) + '</rdf:Description></rdf:RDF>').encode()
        packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
        path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
        document = openmeta.read(str(path))
        count = document.entry_count
        assert openmeta.METADATA_SENSITIVITY_TRANSLATION_CONTRACT_VERSION == 2
        assert document.translate_sensitivity_metadata().entry_count == count
        if not valid:
            try:
                document.translate_sensitivity_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All)
            except ValueError as error:
                assert 'invalid_numeric_value' in str(error) and 'xmp_sensitivity' in str(error)
            else:
                raise AssertionError('contradictory sensitivity group accepted')
            continue
        translated = document.translate_sensitivity_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All)
        assert translated.entry_count == count + 7
        assert translated.translate_sensitivity_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All).entry_count == count + 7
        payload, _ = translated.dump_xmp_portable(include_existing_xmp=False)
        assert b'<exifEX:ISOSpeed>4294967295</exifEX:ISOSpeed>' in payload
        packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + payload
        restored_path = Path(temporary) / f'sensitivity_restored_{fixture_index}.jpg'
        restored_path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
        restored = openmeta.read(str(restored_path))
        assert restored.translate_sensitivity_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All).entry_count == restored.entry_count + 7
        assert document.entry_count == count
    del document, restored

with tempfile.TemporaryDirectory() as temporary:
    names = ('SpectralSensitivity', 'CameraOwnerName', 'BodySerialNumber', 'LensMake', 'LensModel', 'LensSerialNumber')
    flags = ('spectral_sensitivity', 'camera_owner_name', 'body_serial_number', 'lens_make', 'lens_model', 'lens_serial_number')
    mode = openmeta.MetadataTechnicalTranslationSourceMode.All
    for fixture_index, (value, valid) in enumerate(((' 001 &amp; &lt;identity&gt; ', True), ('caf&#233;', False))):
        path = Path(temporary) / f'camera_text_{fixture_index}.jpg'
        xml = ('<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description xmlns:e=\"http://ns.adobe.com/exif/1.0/\" xmlns:x=\"http://cipa.jp/exif/1.0/\">' + ''.join('<' + prefix + ':' + name + '>' + value + '</' + prefix + ':' + name + '>' for prefix, name in zip(('e', 'x', 'x', 'x', 'x', 'x'), names)) + '</rdf:Description></rdf:RDF>').encode()
        packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
        path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
        document = openmeta.read(str(path))
        count = document.entry_count
        assert openmeta.METADATA_CAMERA_TEXT_TRANSLATION_CONTRACT_VERSION == 2
        assert openmeta.METADATA_CAMERA_TEXT_TRANSLATION_MAX_ADDED_ENTRIES == 6
        assert openmeta.METADATA_CAMERA_TEXT_TRANSLATION_MAX_TOTAL_TEXT_BYTES == 24576
        assert document.translate_camera_text_metadata().entry_count == count
        if not valid:
            try:
                document.translate_camera_text_metadata(source_mode=mode)
            except ValueError as error:
                assert 'non_ascii_source' in str(error) and 'xmp_spectral_sensitivity' in str(error)
            else:
                raise AssertionError('non-ASCII camera text accepted')
            continue
        translated = document.translate_camera_text_metadata(source_mode=mode)
        assert translated.entry_count == count + 6
        assert translated.translate_camera_text_metadata(source_mode=mode).entry_count == count + 6
        for disabled in flags:
            selected = document.translate_camera_text_metadata(source_mode=mode, **{disabled + '_to_exif': False})
            assert selected.entry_count == count + 5
        try:
            document.translate_camera_text_metadata(source_mode=mode, max_added_entries=5)
        except ValueError as error:
            assert 'entry_limit_exceeded' in str(error)
        else:
            raise AssertionError('camera text batch budget ignored')
        payload, _ = translated.dump_xmp_portable(include_existing_xmp=False)
        assert b'<exifEX:LensModel> 001 &amp; &lt;identity&gt; </exifEX:LensModel>' in payload
        packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + payload
        restored_path = Path(temporary) / f'camera_text_restored_{fixture_index}.jpg'
        restored_path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
        restored = openmeta.read(str(restored_path))
        assert restored.translate_camera_text_metadata(source_mode=mode).entry_count == restored.entry_count + 6
        assert document.entry_count == count
    del document, restored

with tempfile.TemporaryDirectory() as temporary:
    mode = openmeta.MetadataCaptureTranslationSourceMode.All
    for fixture_index, identity in enumerate(('00112233445566778899aAbBcCdDeEfF', ' 00112233445566778899aAbBcCdDeEfF ')):
        path = Path(temporary) / f'identity_{fixture_index}.jpg'
        xml = (\"<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'><r:Description xmlns:e='http://ns.adobe.com/exif/1.0/' xmlns:x='http://cipa.jp/exif/1.0/'><x:LensSpecification><r:Seq><r:li>50/3</r:li><r:li>200/3</r:li><r:li>2.8</r:li><r:li>0/0</r:li></r:Seq></x:LensSpecification><e:ImageUniqueID>\" + identity + \"</e:ImageUniqueID></r:Description></r:RDF>\").encode()
        packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
        path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
        document = openmeta.read(str(path))
        count = document.entry_count
        assert openmeta.METADATA_IDENTITY_TRANSLATION_CONTRACT_VERSION == 2
        assert document.translate_identity_metadata().entry_count == count
        if identity.startswith(' '):
            try:
                document.translate_identity_metadata(source_mode=mode)
            except ValueError as error:
                assert 'invalid_source_value' in str(error) and 'xmp_image_unique_id' in str(error)
            else:
                raise AssertionError('invalid identity accepted')
            del document
            continue
        translated = document.translate_identity_metadata(source_mode=mode)
        assert translated.entry_count == count + 2
        assert translated.translate_identity_metadata(source_mode=mode).entry_count == count + 2
        for flag in ('lens_specification_to_exif', 'image_unique_id_to_exif'):
            assert document.translate_identity_metadata(source_mode=mode, **{flag: False}).entry_count == count + 1
        try:
            document.translate_identity_metadata(source_mode=mode, max_added_entries=1)
        except ValueError as error:
            assert 'entry_limit_exceeded' in str(error)
        else:
            raise AssertionError('identity budget ignored')
        payload, _ = translated.dump_xmp_portable(include_existing_xmp=False)
        assert b'<exifEX:LensSpecification>' in payload and b'<rdf:li>50/3</rdf:li>' in payload
        assert b'<rdf:li>0/0</rdf:li>' in payload and identity.encode() in payload
        packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + payload
        restored_path = Path(temporary) / f'identity_restored_{fixture_index}.jpg'
        restored_path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
        restored = openmeta.read(str(restored_path))
        assert restored.translate_identity_metadata(source_mode=mode).entry_count == restored.entry_count + 2
        assert document.entry_count == count
        del document, restored
        probe = openmeta.unsafe_transfer_snapshot_probe(
            translated.build_transfer_source_snapshot(),
            target_format=openmeta.TransferTargetFormat.Tiff,
            edit_target_path='identity.tiff',
            target_bytes=bytes([73, 73, 42, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0]),
            include_edited_bytes=True,
        )
        assert probe['overall_status'] == openmeta.TransferStatus.Ok, probe
        assert probe['tiff_merge_existing_exif'] is True, probe
        native_path = Path(temporary) / 'identity.tiff'
        native_path.write_bytes(bytes(probe['edited_bytes']))
        clean_native = openmeta.read(str(native_path))
        promoted = clean_native.translate_identity_metadata(source_mode=openmeta.MetadataCaptureTranslationSourceMode.All)
        assert promoted.entry_count == clean_native.entry_count
        promoted_probe = openmeta.unsafe_transfer_snapshot_probe(
            promoted.build_transfer_source_snapshot(),
            target_format=openmeta.TransferTargetFormat.Tiff,
            edit_target_path='identity.tiff',
            target_bytes=bytes(probe['edited_bytes']),
            include_edited_bytes=True,
        )
        assert promoted_probe['overall_status'] == openmeta.TransferStatus.Ok, promoted_probe
        assert promoted_probe['tiff_merge_existing_exif'] is True, promoted_probe
    del clean_native

with tempfile.TemporaryDirectory() as temporary:
    mode = openmeta.MetadataCaptureTranslationSourceMode.All
    flags = ('shutter_speed_value', 'aperture_value', 'brightness_value', 'exposure_bias_value', 'max_aperture_value')
    for fixture_index, brightness in enumerate(('-0.5', 'Unknown')):
        path = Path(temporary) / f'apex_{fixture_index}.jpg'
        xml = (\"<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'><r:Description xmlns:e='http://ns.adobe.com/exif/1.0/' e:ShutterSpeedValue='-7/3' e:ApertureValue='0' e:ExposureBiasValue='1/3' e:MaxApertureValue='4294967295/2' e:BrightnessValue='\" + brightness + \"'/></r:RDF>\").encode()
        packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
        path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
        document = openmeta.read(str(path))
        count = document.entry_count
        assert openmeta.METADATA_APEX_TRANSLATION_CONTRACT_VERSION == 2
        assert document.translate_apex_metadata().entry_count == count
        translated = document.translate_apex_metadata(source_mode=mode)
        assert translated.entry_count == count + 5
        assert translated.translate_apex_metadata(source_mode=mode).entry_count == count + 5
        for selected in flags:
            assert document.translate_apex_metadata(source_mode=mode, **{name + '_to_exif': name == selected for name in flags}).entry_count == count + 1
        try:
            document.translate_apex_metadata(source_mode=mode, max_operations=4)
        except ValueError as error:
            assert 'operation_limit_exceeded' in str(error)
        else:
            raise AssertionError('APEX transaction limit ignored')
        payload, _ = translated.dump_xmp_portable(include_existing_xmp=False)
        assert b'<exif:ShutterSpeedValue>-7/3</exif:ShutterSpeedValue>' in payload
        assert b'<exif:ApertureValue>0/1</exif:ApertureValue>' in payload
        assert b'<exif:ExposureCompensation>1/3</exif:ExposureCompensation>' in payload
        assert (b'<exif:BrightnessValue>-1/1</exif:BrightnessValue>' if brightness == 'Unknown' else b'<exif:BrightnessValue>-2/4</exif:BrightnessValue>') in payload
        packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + payload
        restored_path = Path(temporary) / f'apex_restored_{fixture_index}.jpg'
        restored_path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
        restored = openmeta.read(str(restored_path))
        assert restored.translate_apex_metadata(source_mode=mode).entry_count == restored.entry_count + 5
        assert document.entry_count == count
    del document, restored

with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary) / 'apex_settings.jpg'
    mode = openmeta.MetadataCaptureTranslationSourceMode.All
    fields = (('ShutterSpeedValue', '6/1'), ('ApertureValue', '3/1'),
              ('BrightnessValue', '-2/4'), ('ExposureBiasValue', '-1/3'),
              ('MaxApertureValue', '2/1'), ('ExposureProgram', '3'),
              ('MeteringMode', '5'), ('SensingMethod', '2'),
              ('CustomRendered', '1'), ('ExposureMode', '2'),
              ('WhiteBalance', '1'), ('SceneCaptureType', '3'),
              ('GainControl', '4'), ('Contrast', '2'), ('Saturation', '1'),
              ('Sharpness', '2'), ('SubjectDistanceRange', '3'))
    attrs = ' '.join(\"e:\" + name + \"='\" + value + \"'\" for name, value in fields)
    xml = (\"<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'><r:Description xmlns:e='http://ns.adobe.com/exif/1.0/' \" + attrs + \"/></r:RDF>\").encode()
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    document = openmeta.read(str(path))
    apex = document.translate_apex_metadata(source_mode=mode)
    translated = apex.translate_capture_settings_metadata(source_mode=mode)
    assert translated.entry_count == document.entry_count + 17
    assert translated.translate_apex_metadata(source_mode=mode).translate_capture_settings_metadata(source_mode=mode).entry_count == translated.entry_count
    try:
        apex.translate_capture_settings_metadata(source_mode=mode, max_added_entries=11)
    except ValueError as error:
        assert 'entry_limit_exceeded' in str(error)
    else:
        raise AssertionError('combined settings budget ignored')
    assert apex.entry_count == document.entry_count + 5
    del document

with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary) / 'capture_spatial.jpg'
    mode = openmeta.MetadataCaptureTranslationSourceMode.All
    xml = b\"<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'><r:Description xmlns:e='http://ns.adobe.com/exif/1.0/' e:FocalPlaneXResolution='10000/3' e:FocalPlaneYResolution='2500' e:FocalPlaneResolutionUnit='cm'><e:SubjectArea><r:Seq><r:li>0</r:li><r:li>65535</r:li><r:li>12</r:li><r:li>34</r:li></r:Seq></e:SubjectArea><e:SubjectLocation><r:Seq><r:li>123</r:li><r:li>456</r:li></r:Seq></e:SubjectLocation></r:Description></r:RDF>\"
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    document = openmeta.read(str(path))
    count = document.entry_count
    assert openmeta.METADATA_CAPTURE_SPATIAL_TRANSLATION_CONTRACT_VERSION == 2
    assert document.translate_capture_spatial_metadata().entry_count == count
    translated = document.translate_capture_spatial_metadata(source_mode=mode)
    assert translated.entry_count == count + 5
    assert translated.translate_capture_spatial_metadata(source_mode=mode).entry_count == count + 5
    for selected in ('focal_plane', 'subject_area', 'subject_location'):
        flags = {name + '_to_exif': name == selected for name in ('focal_plane', 'subject_area', 'subject_location')}
        assert document.translate_capture_spatial_metadata(source_mode=mode, **flags).entry_count == count + (3 if selected == 'focal_plane' else 1)
    try:
        document.translate_capture_spatial_metadata(source_mode=mode, max_operations=4)
    except ValueError as error:
        assert 'operation_limit_exceeded' in str(error)
    else:
        raise AssertionError('capture spatial limit ignored')
    payload, _ = translated.dump_xmp_portable(include_existing_xmp=False)
    assert b'<exif:FocalPlaneXResolution>10000/3</exif:FocalPlaneXResolution>' in payload
    assert b'<exif:SubjectArea>' in payload and b'<rdf:li>65535</rdf:li>' in payload
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + payload
    restored_path = Path(temporary) / 'capture_spatial_restored.jpg'
    restored_path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    restored = openmeta.read(str(restored_path))
    assert restored.translate_capture_spatial_metadata(source_mode=mode).entry_count == restored.entry_count + 5
    assert document.entry_count == count
    probe = openmeta.unsafe_transfer_snapshot_probe(
        translated.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='spatial.tiff',
        target_bytes=bytes([73, 73, 42, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0]),
        include_edited_bytes=True,
    )
    assert probe['overall_status'] == openmeta.TransferStatus.Ok, probe
    assert probe['tiff_merge_existing_exif'] is True, probe
    native_path = Path(temporary) / 'spatial.tiff'
    native_path.write_bytes(bytes(probe['edited_bytes']))
    clean_native = openmeta.read(str(native_path))
    promoted = clean_native.translate_capture_spatial_metadata(source_mode=mode)
    assert promoted.entry_count == clean_native.entry_count
    promoted_probe = openmeta.unsafe_transfer_snapshot_probe(
        promoted.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='spatial.tiff',
        target_bytes=bytes(probe['edited_bytes']),
        include_edited_bytes=True,
    )
    assert promoted_probe['overall_status'] == openmeta.TransferStatus.Ok, promoted_probe
    assert promoted_probe['tiff_merge_existing_exif'] is True, promoted_probe
    exact_payload, _ = promoted.dump_xmp_portable(include_existing_xmp=False)
    assert b'<exif:FocalPlaneXResolution>10000/3</exif:FocalPlaneXResolution>' in exact_payload
    assert b'<rdf:li>65535</rdf:li>' in exact_payload
    del document, restored, clean_native

with tempfile.TemporaryDirectory() as temporary:
    mode = openmeta.MetadataCaptureTranslationSourceMode.All
    for stem, prefix, namespace, fields in [
        ('capture_additional', 'e', 'http://ns.adobe.com/exif/1.0/', [
            ('FocalLengthIn35mmFilm', '65535', 'focal_length_in_35mm_film'),
            ('FileSource', '2', 'file_source'), ('SceneType', '1', 'scene_type')]),
        ('environment', 'x', 'http://cipa.jp/exif/1.0/', [
            ('Temperature', '-41/2', 'temperature'), ('Humidity', '301/3', 'humidity'),
            ('Pressure', '7/4294967295', 'pressure'), ('WaterDepth', '-7/-1', 'water_depth'),
            ('Acceleration', '980665', 'acceleration'), ('CameraElevationAngle', '-180', 'camera_elevation_angle')])]:
        path = Path(temporary) / f'{stem}.jpg'
        properties = ''.join(f'<{prefix}:{name}>{value}</{prefix}:{name}>' for name, value, _ in fields)
        xml = (f'<r:RDF xmlns:r=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><r:Description xmlns:{prefix}=\"{namespace}\">' + properties + '</r:Description></r:RDF>').encode()
        packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
        path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
        document = openmeta.read(str(path))
        count = document.entry_count
        method = getattr(document, 'translate_' + stem + '_metadata')
        assert getattr(openmeta, 'METADATA_' + stem.upper() + '_TRANSLATION_CONTRACT_VERSION') == 2
        assert method().entry_count == count
        translated = method(source_mode=mode)
        assert translated.entry_count == count + len(fields)
        assert getattr(translated, 'translate_' + stem + '_metadata')(source_mode=mode).entry_count == translated.entry_count
        for _, _, selected in fields:
            flags = {flag + '_to_exif': flag == selected for _, _, flag in fields}
            assert method(source_mode=mode, **flags).entry_count == count + 1
        for bound in ('max_operations', 'max_added_entries'):
            try:
                method(source_mode=mode, **{bound: len(fields) - 1})
            except ValueError as error:
                assert 'limit_exceeded' in str(error)
            else:
                raise AssertionError(stem + ' ignored ' + bound)
        payload, _ = translated.dump_xmp_portable(include_existing_xmp=False)
        if stem == 'environment':
            assert b'<exifEX:Pressure>7/4294967295</exifEX:Pressure>' in payload
            assert b'<exifEX:WaterDepth>-7/-1</exifEX:WaterDepth>' in payload
        else:
            assert b'<exif:FileSource>2</exif:FileSource>' in payload
        packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + payload
        restored_path = Path(temporary) / f'{stem}_restored.jpg'
        restored_path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
        restored = openmeta.read(str(restored_path))
        assert getattr(restored, 'translate_' + stem + '_metadata')(source_mode=mode).entry_count == restored.entry_count + len(fields)
        assert document.entry_count == count
        probe = openmeta.unsafe_transfer_snapshot_probe(
            translated.build_transfer_source_snapshot(),
            target_format=openmeta.TransferTargetFormat.Tiff,
            edit_target_path='additional_environment.tiff',
            target_bytes=bytes([73, 73, 42, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0]),
            include_edited_bytes=True,
        )
        assert probe['overall_status'] == openmeta.TransferStatus.Ok, probe
        assert probe['tiff_merge_existing_exif'] is True, probe
        native_path = Path(temporary) / f'{stem}.tiff'
        native_path.write_bytes(bytes(probe['edited_bytes']))
        clean_native = openmeta.read(str(native_path))
        promoted = getattr(clean_native, 'translate_' + stem + '_metadata')(source_mode=mode)
        assert promoted.entry_count == clean_native.entry_count
        promoted_probe = openmeta.unsafe_transfer_snapshot_probe(
            promoted.build_transfer_source_snapshot(),
            target_format=openmeta.TransferTargetFormat.Tiff,
            edit_target_path='additional_environment.tiff',
            target_bytes=bytes(probe['edited_bytes']),
            include_edited_bytes=True,
        )
        assert promoted_probe['overall_status'] == openmeta.TransferStatus.Ok, promoted_probe
        assert promoted_probe['tiff_merge_existing_exif'] is True, promoted_probe
        del document, restored, clean_native, method

with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary) / 'encoding_composite.jpg'
    xml = b'<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description xmlns:e=\"http://ns.adobe.com/exif/1.0/\" xmlns:x=\"http://cipa.jp/exif/1.0/\"><x:Gamma>11/5</x:Gamma><e:CompressedBitsPerPixel>7/3</e:CompressedBitsPerPixel>\\n<e:ComponentsConfiguration><rdf:Seq><rdf:li>1</rdf:li><rdf:li>2</rdf:li><rdf:li>3</rdf:li><rdf:li>0</rdf:li></rdf:Seq></e:ComponentsConfiguration>\\n<x:CompositeImage>3</x:CompositeImage>\\n<x:SourceImageNumberOfCompositeImage><rdf:Seq><rdf:li>4</rdf:li><rdf:li>2</rdf:li></rdf:Seq></x:SourceImageNumberOfCompositeImage>\\n<x:SourceExposureTimesOfCompositeImage rdf:parseType=\"Resource\">\\n<x:TotalExposurePeriod>5/3</x:TotalExposurePeriod><x:SumOfExposureTimesOfAll>4/3</x:SumOfExposureTimesOfAll>\\n<x:SumOfExposureTimesOfUsed>0/0</x:SumOfExposureTimesOfUsed>\\n<x:MaxExposureTimesOfAll>1/2</x:MaxExposureTimesOfAll><x:MaxExposureTimesOfUsed>0/0</x:MaxExposureTimesOfUsed>\\n<x:MinExposureTimesOfAll>1/6</x:MinExposureTimesOfAll><x:MinExposureTimesOfUsed>0/0</x:MinExposureTimesOfUsed>\\n<x:NumberOfSequences>2</x:NumberOfSequences><x:NumberOfImagesInSequences>2</x:NumberOfImagesInSequences>\\n<x:Values><rdf:Seq><rdf:li>1/2</rdf:li><rdf:li>1/6</rdf:li><rdf:li>1/2</rdf:li><rdf:li>1/6</rdf:li></rdf:Seq></x:Values>\\n</x:SourceExposureTimesOfCompositeImage></rdf:Description></rdf:RDF>'
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    document = openmeta.read(str(path))
    count = document.entry_count
    mode = openmeta.MetadataCaptureTranslationSourceMode.All
    translated = document
    for api in ('image_encoding', 'composite'):
        method = getattr(document, 'translate_' + api + '_metadata')
        assert getattr(openmeta, 'METADATA_' + api.upper() + '_TRANSLATION_CONTRACT_VERSION') == 2
        assert method().entry_count == count
        assert method(source_mode=mode).entry_count == count + 3
        translated = getattr(translated, 'translate_' + api + '_metadata')(source_mode=mode)
        for bound, limit in [('max_added_entries', 2), ('max_operations', 2), ('max_total_text_bytes', 1)]:
            try:
                method(source_mode=mode, **{bound: limit})
            except ValueError:
                pass
            else:
                raise AssertionError(api + ' ignored ' + bound)
    assert translated.entry_count == count + 6
    for name in ('XmpGamma', 'XmpCompressedBitsPerPixel', 'XmpComponentsConfiguration', 'XmpCompositeImage', 'XmpTemperature'):
        assert getattr(openmeta.MetadataCaptureTranslationMapping, name).name == name
    try:
        document.translate_composite_metadata(source_mode=mode, max_exposure_values=3)
    except ValueError as error:
        assert 'source_limit_exceeded' in str(error)
    else:
        raise AssertionError('composite ignored the exposure bound')
    probe = openmeta.unsafe_transfer_snapshot_probe(
        translated.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='encoding_composite.tiff',
        target_bytes=bytes([73, 73, 42, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0]),
        include_edited_bytes=True,
    )
    assert probe['overall_status'] == openmeta.TransferStatus.Ok, probe
    assert probe['tiff_merge_existing_exif'] is True, probe
    native_path = Path(temporary) / 'encoding_composite.tiff'
    native_path.write_bytes(bytes(probe['edited_bytes']))
    clean_native = openmeta.read(str(native_path))
    promoted = clean_native.translate_composite_metadata(source_mode=mode)
    assert promoted.entry_count == clean_native.entry_count
    promoted_probe = openmeta.unsafe_transfer_snapshot_probe(
        promoted.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='encoding_composite.tiff',
        target_bytes=bytes(probe['edited_bytes']),
        include_edited_bytes=True,
    )
    assert promoted_probe['overall_status'] == openmeta.TransferStatus.Ok, promoted_probe
    assert promoted_probe['tiff_merge_existing_exif'] is True, promoted_probe
    payload, _ = translated.dump_xmp_portable(include_existing_xmp=False)
    assert b'<exifEX:Gamma>11/5</exifEX:Gamma>' in payload
    assert b'<exifEX:SumOfExposureTimesOfUsed>0/0</exifEX:SumOfExposureTimesOfUsed>' in payload
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + payload
    restored_path = Path(temporary) / 'encoding_composite_restored.jpg'
    restored_path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    restored = openmeta.read(str(restored_path))
    result = restored.translate_image_encoding_metadata(source_mode=mode).translate_composite_metadata(source_mode=mode)
    assert result.entry_count == restored.entry_count + 6
    assert document.entry_count == count
    del document, clean_native, restored, method

with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary) / 'structured_capture.jpg'
    xml = b'''<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description xmlns:e=\"http://ns.adobe.com/exif/1.0/\"><e:OECF rdf:parseType=\"Resource\"><e:Columns>2</e:Columns><e:Rows>2</e:Rows>
<e:Names><rdf:Seq><rdf:li> log input </rdf:li><rdf:li>R&amp;G</rdf:li></rdf:Seq></e:Names>
<e:Values><rdf:Seq><rdf:li>-3/2</rdf:li><rdf:li>124/10</rdf:li><rdf:li>-1/-2</rdf:li><rdf:li>-2147483648/2147483647</rdf:li></rdf:Seq></e:Values></e:OECF>
<e:SpatialFrequencyResponse rdf:parseType=\"Resource\"><e:Columns>2</e:Columns><e:Rows>2</e:Rows>
<e:Names><rdf:Seq><rdf:li>Frequency</rdf:li><rdf:li>Response</rdf:li></rdf:Seq></e:Names>
<e:Values><rdf:Seq><rdf:li>1/10</rdf:li><rdf:li>1/1</rdf:li><rdf:li>2/10</rdf:li><rdf:li>9/10</rdf:li></rdf:Seq></e:Values></e:SpatialFrequencyResponse>
<e:CFAPattern rdf:parseType=\"Resource\"><e:Columns>3</e:Columns><e:Rows>2</e:Rows>
<e:Values><rdf:Seq><rdf:li>0</rdf:li><rdf:li>1</rdf:li><rdf:li>2</rdf:li><rdf:li>3</rdf:li><rdf:li>4</rdf:li><rdf:li>6</rdf:li></rdf:Seq></e:Values></e:CFAPattern>
<e:DeviceSettingDescription rdf:parseType=\"Resource\"><e:Columns>32</e:Columns><e:Rows>2</e:Rows>
<e:Values><rdf:Seq><rdf:li> &#26085;&#26412;&#35486; &amp; &lt; &gt; &#13;&#10;&#9; </rdf:li><rdf:li>&#128512;</rdf:li><rdf:li></rdf:li></rdf:Seq></e:Values></e:DeviceSettingDescription>
</rdf:Description></rdf:RDF>'''
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    document = openmeta.read(str(path))
    count = document.entry_count
    mode = openmeta.MetadataCaptureTranslationSourceMode.All
    assert document.translate_structured_capture_metadata().entry_count == count
    translated = document.translate_structured_capture_metadata(source_mode=mode)
    assert translated.entry_count == count + 4
    assert translated.translate_structured_capture_metadata(source_mode=mode).entry_count == translated.entry_count
    assert openmeta.METADATA_STRUCTURED_CAPTURE_TRANSLATION_CONTRACT_VERSION == 2
    assert openmeta.METADATA_STRUCTURED_CAPTURE_TRANSLATION_MAX_VALUES == 4096
    for name in ('XmpOecf', 'XmpSpatialFrequencyResponse', 'XmpCfaPattern', 'XmpDeviceSettingDescription'):
        assert getattr(openmeta.MetadataCaptureTranslationMapping, name).name == name
    for bound, limit in [('max_added_entries', 3), ('max_operations', 3), ('max_columns', 1), ('max_values', 3), ('max_payload_bytes', 4), ('max_text_bytes_per_property', 1), ('max_total_text_bytes', 1)]:
        try:
            document.translate_structured_capture_metadata(source_mode=mode, **{bound: limit})
        except ValueError:
            pass
        else:
            raise AssertionError('structured capture ignored ' + bound)
    payload, _ = translated.dump_xmp_portable(include_existing_xmp=False)
    assert b'<rdf:li>-1/-2</rdf:li>' in payload
    assert b'<rdf:li> log input </rdf:li>' in payload
    assert b'&#13;&#10;&#9;' in payload
    assert b'<rdf:li></rdf:li>' in payload
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + payload
    restored_path = Path(temporary) / 'structured_capture_restored.jpg'
    restored_path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    probe = openmeta.unsafe_transfer_snapshot_probe(
        translated.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='structured_capture.tiff',
        target_bytes=bytes([73, 73, 42, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0]),
        include_edited_bytes=True,
    )
    assert probe['overall_status'] == openmeta.TransferStatus.Ok, probe
    assert probe['tiff_merge_existing_exif'] is True, probe
    native_path = Path(temporary) / 'structured_capture.tiff'
    native_path.write_bytes(bytes(probe['edited_bytes']))
    clean_native = openmeta.read(str(native_path))
    promoted = clean_native.translate_structured_capture_metadata(source_mode=mode)
    assert promoted.entry_count == clean_native.entry_count
    promoted_probe = openmeta.unsafe_transfer_snapshot_probe(
        promoted.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='structured_capture.tiff',
        target_bytes=bytes(probe['edited_bytes']),
        include_edited_bytes=True,
    )
    assert promoted_probe['overall_status'] == openmeta.TransferStatus.Ok, promoted_probe
    assert promoted_probe['tiff_merge_existing_exif'] is True, promoted_probe
    restored = openmeta.read(str(restored_path)).translate_structured_capture_metadata(source_mode=mode)
    again, _ = restored.dump_xmp_portable(include_existing_xmp=False)
    assert again == payload
    assert document.entry_count == count
    del document, clean_native


with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary) / 'exif_text.jpg'
    xml = b'<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description xmlns:e=\"http://ns.adobe.com/exif/1.0/\" xmlns:x=\"http://cipa.jp/exif/1.0/\"><e:ExifVersion>0300</e:ExifVersion><e:FlashpixVersion>0100</e:FlashpixVersion><e:UserComment><rdf:Alt><rdf:li xml:lang=\"x-default\"> &#26085;&#26412; &#13;&#10;&#9; </rdf:li><rdf:li xml:lang=\"de\">Kommentar</rdf:li></rdf:Alt></e:UserComment><x:ImageTitle>&#26085;&#26412;</x:ImageTitle><x:CameraOwnerName>&#26085;&#26412;</x:CameraOwnerName><x:LensMake>&#26085;&#26412;</x:LensMake><x:LensModel>&#26085;&#26412;</x:LensModel></rdf:Description></rdf:RDF>'
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet)+2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    document = openmeta.read(str(path))
    count = document.entry_count
    mode = openmeta.MetadataCaptureTranslationSourceMode.All
    assert document.translate_exif_text_metadata().entry_count == count
    translated = document.translate_exif_text_metadata(source_mode=mode)
    assert translated.entry_count == count + 7
    assert translated.translate_exif_text_metadata(source_mode=mode).entry_count == translated.entry_count
    assert openmeta.METADATA_EXIF_TEXT_TRANSLATION_CONTRACT_VERSION == 2
    assert openmeta.METADATA_EXIF_TEXT_TRANSLATION_MAX_ADDED_ENTRIES == 13
    assert openmeta.MetadataCaptureTranslationMapping.XmpUserComment.name == 'XmpUserComment'
    for bound, limit in [('max_added_entries', 6), ('max_operations', 6), ('max_text_bytes_per_property', 1), ('max_total_text_bytes', 1)]:
        try:
            document.translate_exif_text_metadata(source_mode=mode, **{bound: limit})
        except ValueError:
            pass
        else:
            raise AssertionError('EXIF text ignored ' + bound)
    payload, _ = translated.dump_xmp_portable(include_existing_xmp=True,
        existing_standard_namespace_policy=openmeta.XmpExistingStandardNamespacePolicy.CanonicalizeManaged)
    assert b'Kommentar' in payload and b'&#13;&#10;&#9;' in payload
    native_probe = openmeta.unsafe_transfer_snapshot_probe(
        translated.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='exif_text.tiff',
        target_bytes=bytes([73, 73, 42, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0]),
        include_edited_bytes=True,
    )
    assert native_probe['overall_status'] == openmeta.TransferStatus.Ok, native_probe
    assert native_probe['tiff_merge_existing_exif'] is True, native_probe
    native_path = Path(temporary) / 'exif_text.tiff'
    native_path.write_bytes(bytes(native_probe['edited_bytes']))
    clean_native = openmeta.read(str(native_path))
    promoted = clean_native.translate_exif_text_metadata(source_mode=mode)
    assert promoted.entry_count == clean_native.entry_count
    assert promoted.translate_exif_text_metadata(source_mode=mode).entry_count == promoted.entry_count
    promoted_probe = openmeta.unsafe_transfer_snapshot_probe(
        promoted.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='exif_text.tiff',
        target_bytes=bytes(native_probe['edited_bytes']),
        include_edited_bytes=True,
    )
    assert promoted_probe['overall_status'] == openmeta.TransferStatus.Ok, promoted_probe
    assert promoted_probe['tiff_merge_existing_exif'] is True, promoted_probe
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + payload
    restored_path = Path(temporary) / 'exif_text_restored.jpg'
    restored_path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet)+2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    restored = openmeta.read(str(restored_path)).translate_exif_text_metadata(source_mode=mode)
    again, _ = restored.dump_xmp_portable(include_existing_xmp=True,
        existing_standard_namespace_policy=openmeta.XmpExistingStandardNamespacePolicy.CanonicalizeManaged)
    assert again == payload
    assert document.entry_count == count
    del document, clean_native

with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary) / 'development_correction.jpg'
    xml = b'<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description xmlns:x=\"http://cipa.jp/exif/1.0/\"><x:DevelopmentType rdf:parseType=\"Resource\"><x:DevelopmentCharacterstic>1</x:DevelopmentCharacterstic><x:FactoryDefault>4</x:FactoryDefault></x:DevelopmentType><x:DevelopmentTypeDescription>Developed by host</x:DevelopmentTypeDescription><x:DistortionCorrection>1</x:DistortionCorrection><x:ChromaticAberrationCorrection>0</x:ChromaticAberrationCorrection><x:ShadingCorrection>1</x:ShadingCorrection><x:NoiseReduction>3</x:NoiseReduction></rdf:Description></rdf:RDF>'
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    document = openmeta.read(str(path))
    count = document.entry_count
    mode = openmeta.MetadataCaptureTranslationSourceMode.All
    assert document.translate_development_correction_metadata().entry_count == count
    try:
        document.translate_development_correction_metadata(source_mode=mode)
    except ValueError as error:
        assert 'incomplete_source' in str(error)
    else:
        raise AssertionError('development correction accepted an implicit EXIF version')
    translated = document.translate_development_correction_metadata(source_mode=mode, exif_version=310)
    assert translated.entry_count == count + 6
    assert translated.translate_development_correction_metadata(source_mode=mode, exif_version=310).entry_count == translated.entry_count
    assert openmeta.METADATA_DEVELOPMENT_CORRECTION_TRANSLATION_CONTRACT_VERSION == 2
    native_probe = openmeta.unsafe_transfer_snapshot_probe(
        translated.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='development.tiff',
        target_bytes=bytes([73, 73, 42, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0]),
        include_edited_bytes=True,
    )
    assert native_probe['overall_status'] == openmeta.TransferStatus.Ok, native_probe
    assert native_probe['tiff_merge_existing_exif'] is True, native_probe
    native_path = Path(temporary) / 'development.tiff'
    native_path.write_bytes(bytes(native_probe['edited_bytes']))
    clean_native = openmeta.read(str(native_path))
    promoted = clean_native.translate_development_correction_metadata(source_mode=mode, exif_version=310)
    assert promoted.entry_count == clean_native.entry_count
    promoted_probe = openmeta.unsafe_transfer_snapshot_probe(
        promoted.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='development.tiff',
        target_bytes=bytes(native_probe['edited_bytes']),
        include_edited_bytes=True,
    )
    assert promoted_probe['overall_status'] == openmeta.TransferStatus.Ok, promoted_probe
    assert promoted_probe['tiff_merge_existing_exif'] is True, promoted_probe
    assert openmeta.METADATA_DEVELOPMENT_CORRECTION_TRANSLATION_MAX_ADDED_ENTRIES == 6
    for name in ('XmpDevelopmentType', 'XmpDevelopmentTypeDescription', 'XmpDistortionCorrection', 'XmpChromaticAberrationCorrection', 'XmpShadingCorrection', 'XmpNoiseReduction'):
        assert getattr(openmeta.MetadataCaptureTranslationMapping, name).name == name
    for bound, limit in [('max_added_entries', 5), ('max_operations', 5), ('max_text_bytes_per_property', 1), ('max_total_text_bytes', 1)]:
        try:
            document.translate_development_correction_metadata(source_mode=mode, exif_version=310, **{bound: limit})
        except ValueError:
            pass
        else:
            raise AssertionError('development correction ignored ' + bound)
    payload, _ = translated.dump_xmp_portable(include_existing_xmp=False)
    assert b'<exifEX:DevelopmentType rdf:parseType=\"Resource\">' in payload
    assert b'<exifEX:DevelopmentCharacterstic>1</exifEX:DevelopmentCharacterstic>' in payload
    assert b'<exifEX:FactoryDefault>4</exifEX:FactoryDefault>' in payload
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + payload
    restored_path = Path(temporary) / 'development_correction_restored.jpg'
    restored_path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    restored = openmeta.read(str(restored_path)).translate_development_correction_metadata(source_mode=mode, exif_version=300)
    again, _ = restored.dump_xmp_portable(include_existing_xmp=False)
    assert again == payload
    assert document.entry_count == count
    del document, clean_native

with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary) / 'learning_opt_out_in.jpg'
    xml = b'<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description xmlns:x=\"http://cipa.jp/exif/1.0/\"><x:LearningOptOutIn rdf:parseType=\"Resource\"><x:NumberOfSets>3</x:NumberOfSets><x:Values><rdf:Seq><rdf:li>0</rdf:li><rdf:li>2</rdf:li><rdf:li>1</rdf:li><rdf:li>1</rdf:li><rdf:li>4</rdf:li><rdf:li>0</rdf:li></rdf:Seq></x:Values></x:LearningOptOutIn></rdf:Description></rdf:RDF>'
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    document = openmeta.read(str(path))
    count = document.entry_count
    mode = openmeta.MetadataCaptureTranslationSourceMode.All
    assert document.translate_learning_opt_out_in_metadata().entry_count == count
    translated = document.translate_learning_opt_out_in_metadata(source_mode=mode, exif_version=310)
    assert translated.entry_count == count + 1
    assert translated.translate_learning_opt_out_in_metadata(source_mode=mode, exif_version=310).entry_count == translated.entry_count
    assert openmeta.METADATA_LEARNING_OPT_OUT_IN_TRANSLATION_CONTRACT_VERSION == 2
    native_probe = openmeta.unsafe_transfer_snapshot_probe(
        translated.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='learning.tiff',
        target_bytes=bytes([73, 73, 42, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0]),
        include_edited_bytes=True,
    )
    assert native_probe['overall_status'] == openmeta.TransferStatus.Ok, native_probe
    assert native_probe['tiff_merge_existing_exif'] is True, native_probe
    native_path = Path(temporary) / 'learning.tiff'
    native_path.write_bytes(bytes(native_probe['edited_bytes']))
    clean_native = openmeta.read(str(native_path))
    promoted = clean_native.translate_learning_opt_out_in_metadata(source_mode=mode, exif_version=310)
    assert promoted.entry_count == clean_native.entry_count
    promoted_probe = openmeta.unsafe_transfer_snapshot_probe(
        promoted.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='learning.tiff',
        target_bytes=bytes(native_probe['edited_bytes']),
        include_edited_bytes=True,
    )
    assert promoted_probe['overall_status'] == openmeta.TransferStatus.Ok, promoted_probe
    assert promoted_probe['tiff_merge_existing_exif'] is True, promoted_probe
    assert openmeta.METADATA_LEARNING_OPT_OUT_IN_TRANSLATION_MAX_SETS == 64
    assert openmeta.MetadataCaptureTranslationMapping.XmpLearningOptOutIn.name == 'XmpLearningOptOutIn'
    for bound, limit in [('max_added_entries', 0), ('max_operations', 0), ('max_sets', 0), ('max_text_bytes_per_property', 0), ('max_total_text_bytes', 1)]:
        try:
            translated.translate_learning_opt_out_in_metadata(source_mode=mode, exif_version=310, **{bound: limit})
        except ValueError:
            pass
        else:
            raise AssertionError('LearningOptOutIn ignored ' + bound)
    payload, _ = translated.dump_xmp_portable(include_existing_xmp=False)
    assert b'<exifEX:LearningOptOutIn rdf:parseType=\"Resource\">' in payload
    assert b'<exifEX:NumberOfSets>3</exifEX:NumberOfSets>' in payload
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + payload
    restored_path = Path(temporary) / 'learning_opt_out_in_restored.jpg'
    restored_path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    restored = openmeta.read(str(restored_path)).translate_learning_opt_out_in_metadata(source_mode=mode, exif_version=300)
    again, _ = restored.dump_xmp_portable(include_existing_xmp=False)
    assert again == payload
    assert document.entry_count == count
    del document, clean_native

with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary) / 'profile_authoring.jpg'
    xml = b'<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description xmlns:t=\"http://ns.adobe.com/tiff/1.0/\" xmlns:e=\"http://ns.adobe.com/exif/1.0/\"><t:ImageDescription>A scene</t:ImageDescription><t:Artist>A. Photographer</t:Artist><t:Copyright>Copyright 2026</t:Copyright><e:ColorSpace>sRGB</e:ColorSpace><e:RelatedSoundFile>SOUND.WAV</e:RelatedSoundFile></rdf:Description></rdf:RDF>'
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    document = openmeta.read(str(path))
    count = document.entry_count
    mode = openmeta.MetadataCaptureTranslationSourceMode.All
    translated = document.translate_xmp_profile_metadata(source_mode=mode)
    assert translated.entry_count == count + 5
    assert translated.translate_xmp_profile_metadata(source_mode=mode).entry_count == translated.entry_count
    assert openmeta.METADATA_PROFILE_TRANSLATION_CONTRACT_VERSION == 2
    assert openmeta.METADATA_PROFILE_TRANSLATION_MAX_ADDED_ENTRIES == 5
    native_probe = openmeta.unsafe_transfer_snapshot_probe(
        translated.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='profile.tiff',
        target_bytes=bytes([73, 73, 42, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0]),
        include_edited_bytes=True,
    )
    assert native_probe['overall_status'] == openmeta.TransferStatus.Ok, native_probe
    assert native_probe['tiff_merge_existing_exif'] is True, native_probe
    native_path = Path(temporary) / 'profile.tiff'
    native_path.write_bytes(bytes(native_probe['edited_bytes']))
    clean_native = openmeta.read(str(native_path))
    promoted = clean_native.translate_xmp_profile_metadata(source_mode=mode)
    assert promoted.entry_count == clean_native.entry_count
    promoted_probe = openmeta.unsafe_transfer_snapshot_probe(
        promoted.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='profile.tiff',
        target_bytes=bytes(native_probe['edited_bytes']),
        include_edited_bytes=True,
    )
    assert promoted_probe['overall_status'] == openmeta.TransferStatus.Ok, promoted_probe
    assert promoted_probe['tiff_merge_existing_exif'] is True, promoted_probe
    for name in ('XmpTiffImageDescription', 'XmpTiffArtist', 'XmpTiffCopyright', 'XmpColorSpace', 'XmpRelatedSoundFile'):
        assert getattr(openmeta.MetadataCaptureTranslationMapping, name).name == name
    for bound, limit in [('max_added_entries', 4), ('max_operations', 4), ('max_text_bytes_per_property', 1), ('max_total_text_bytes', 1)]:
        try:
            document.translate_xmp_profile_metadata(source_mode=mode, **{bound: limit})
        except ValueError:
            pass
        else:
            raise AssertionError('profile translation ignored ' + bound)
    payload, _ = translated.dump_xmp_portable(include_existing_xmp=False)
    assert b'<tiff:ImageDescription>A scene</tiff:ImageDescription>' in payload
    assert b'<exif:ColorSpace>sRGB</exif:ColorSpace>' in payload
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + payload
    restored_path = Path(temporary) / 'profile_authoring_restored.jpg'
    restored_path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    restored = openmeta.read(str(restored_path)).translate_xmp_profile_metadata(source_mode=mode)
    again, _ = restored.dump_xmp_portable(include_existing_xmp=False)
    assert again == payload
    assert document.entry_count == count
    del document, clean_native

with tempfile.TemporaryDirectory() as temporary:
    import struct
    path = Path(temporary) / 'gps_combined.jpg'
    fields = [('GPSLatitude', '35,48.125N'), ('GPSLongitude', '139,34,55.25W'), ('GPSAltitudeRef', '1'), ('GPSAltitude', '2469/20'), ('GPSTimeStamp', '2024-03-01T00:30:12.125+01:00'), ('GPSSpeedRef', 'knots'), ('GPSSpeed', '12345/100'), ('GPSTrackRef', 'True North'), ('GPSTrack', '359.99'), ('GPSImgDirectionRef', 'M'), ('GPSImgDirection', '45.5'), ('GPSDestLatitude', '35,48.125S'), ('GPSDestLongitude', '139,34,55.25E'), ('GPSDestBearingRef', 'T'), ('GPSDestBearing', '359.99'), ('GPSDestDistanceRef', 'Nautical miles'), ('GPSDestDistance', '12345/100'), ('GPSStatus', 'A'), ('GPSMeasureMode', '3'), ('GPSDOP', '3/2'), ('GPSDifferential', '1'), ('GPSHPositioningError', '5/2'), ('GPSSatellites', '04 07 12'), ('GPSMapDatum', 'WGS-84'), ('GPSProcessingMethod', 'GPS WLAN'), ('GPSAreaInformation', 'Tokyo')]
    xml = (\"<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'><r:Description xmlns:e='http://ns.adobe.com/exif/1.0/' \" +
           ' '.join(\"e:\" + name + \"='\" + value + \"'\" for name, value in fields) + \"/></r:RDF>\").encode()
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + xml
    path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    original = openmeta.read(str(path))
    gps_source_count = original.entry_count
    mode = openmeta.MetadataGpsTranslationSourceMode.All
    translated = original
    for method in ('translate_gps_metadata', 'translate_gps_navigation_metadata',
                   'translate_gps_destination_metadata', 'translate_gps_quality_metadata',
                   'translate_gps_text_metadata'):
        translated = getattr(translated, method)(source_mode=mode)
    assert translated.entry_count == original.entry_count + 32
    probe = openmeta.unsafe_transfer_snapshot_probe(
        translated.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='memory_gps.tiff',
        target_bytes=bytes.fromhex('49492a0008000000000000000000'),
        include_edited_bytes=True)
    assert probe['overall_status'] == openmeta.TransferStatus.Ok, probe
    assert probe['tiff_merge_existing_gps'] is True and probe['tiff_gps_removals'] == [], probe
    assert probe['edit_apply_status'] == openmeta.TransferStatus.Ok, probe
    def gps_entries(data):
        offset = struct.unpack_from('<I', data, 4)[0]
        size = struct.unpack_from('<H', data, offset)[0]
        gps_offset = next(struct.unpack_from('<I', data, offset + 2 + 12 * i + 8)[0]
                          for i in range(size) if struct.unpack_from('<H', data, offset + 2 + 12 * i)[0] == 0x8825)
        size = struct.unpack_from('<H', data, gps_offset)[0]
        result = {}
        widths = {1: 1, 2: 1, 3: 2, 5: 8, 7: 1}
        for i in range(size):
            entry = gps_offset + 2 + 12 * i
            tag, kind, count, position = struct.unpack_from('<HHII', data, entry)
            length = widths[kind] * count
            if length <= 4:
                position = entry + 8
            result[tag] = (kind, count, data[position:position + length])
        return result
    before = gps_entries(bytes(probe['edited_bytes']))
    assert set(before) == set(range(32))
    partial_xml = b\"<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'><r:Description xmlns:e='http://ns.adobe.com/exif/1.0/' e:GPSLatitude='36,1N'/></r:RDF>\"
    packet = b'http://ns.adobe.com/xap/1.0/' + bytes([0]) + partial_xml
    partial_path = Path(temporary) / 'gps_combined_partial.jpg'
    partial_path.write_bytes(bytes.fromhex('ffd8ffe1') + (len(packet) + 2).to_bytes(2, 'big') + packet + bytes.fromhex('ffd9'))
    partial = openmeta.read(str(partial_path)).translate_gps_metadata(source_mode=mode)
    changed = openmeta.unsafe_transfer_snapshot_probe(
        partial.build_transfer_source_snapshot(),
        target_format=openmeta.TransferTargetFormat.Tiff,
        edit_target_path='memory_gps.tiff', target_bytes=bytes(probe['edited_bytes']),
        include_edited_bytes=True)
    assert changed['overall_status'] == openmeta.TransferStatus.Ok, changed
    assert changed['edit_apply_status'] == openmeta.TransferStatus.Ok, changed
    after = gps_entries(bytes(changed['edited_bytes']))
    assert set(after) == set(range(32)) and after[2] != before[2]
    assert all(after[tag] == value for tag, value in before.items() if tag not in (1, 2))
    assert original.entry_count == gps_source_count
    del original

assert openmeta.metadata_editing_status_name(
    openmeta.MetadataEditingStatus.ResourceLimitExceeded) == 'resource_limit_exceeded'
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory) / 'limited.tiff'
    path.write_bytes(b'II' + struct.pack('<HIH', 42, 8, 1)
                     + struct.pack('<HHII', 0x0112, 3, 1, 1) + bytes(4))
    policy = openmeta.ResourcePolicy()
    limits = policy.exif_limits
    limits.max_total_entries = 1
    policy.exif_limits = limits
    limited = openmeta.read(str(path), policy=policy)
    assert limited.entry_count == 1
    assert limited.edit_metadata([]).entry_count == 1
    before = limited.dump_xmp_portable()[0]
    operation = openmeta.metadata_edit_add(
        openmeta.metadata_creation_text(K.Title, 'must fail'))
    try:
        limited.edit_metadata([operation])
    except ValueError as exc:
        assert 'resource_limit_exceeded' in str(exc)
    else:
        raise AssertionError('logical edit ignored inherited entry limit')
    assert limited.entry_count == 1 and limited.dump_xmp_portable()[0] == before
    control = openmeta.read(str(path)).edit_metadata([operation])
    assert control.entry_count == 2
    del limited

print('openmeta metadata editing smoke ok')
")

set(_py_script "${WORK_DIR}/metadata_editing_smoke.py")
file(WRITE "${_py_script}" "${_py_code}")

execute_process(
  COMMAND "${CMAKE_COMMAND}" -E env
          "PYTHONPATH=${OPENMETA_PYTHONPATH}"
          "${OPENMETA_PYTHON_EXECUTABLE}" "${_py_script}"
  RESULT_VARIABLE _rv
  OUTPUT_VARIABLE _out
  ERROR_VARIABLE _err
)
if(NOT _rv EQUAL 0)
  message(FATAL_ERROR
    "python metadata editing smoke failed (${_rv})\nstdout:\n${_out}\nstderr:\n${_err}")
endif()

message(STATUS "python metadata editing smoke gate passed")
