// SPDX-License-Identifier: Apache-2.0

#include "metadata_container_test_fixture.h"
#include "openmeta/metadata_create_only.h"
#include "openmeta/metadata_named_editing.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    using Mode   = MetadataNamedEditMode;
    using Status = MetadataNamedEditStatus;
    using Field  = MetadataAssignment;

    constexpr std::string_view kDc = "http://purl.org/dc/elements/1.1/";

    std::string_view text_at(const MetaStore& store, const MetaKeyView& key,
                             size_t position = 0U)
    {
        const auto ids = store.find_all(key);
        if (position >= ids.size())
            return {};
        const auto& value = store.entry(ids[position]).value;
        if (value.kind != MetaValueKind::Text
            && value.kind != MetaValueKind::Bytes
            && !(value.kind == MetaValueKind::Array
                 && value.elem_type == MetaElementType::U8))
            return {};
        const auto bytes = store.arena().span(value.data.span);
        return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
    }

    TEST(NamedEdits, PreconditionFailureCannotPublishPartialChanges)
    {
        MetaStore store;
        const Field original[] = { { "IFD0:Artist", "A" },
                                   { "ExifIFD:BodySerialNumber", "123" } };
        ASSERT_TRUE(create_named_metadata(original, &store).ok());
        const auto artist = make_exif_tag_key_view("ifd0", 0x013bU);
        const auto serial = make_exif_tag_key_view("exififd", 0xa431U);
        const auto check  = [&](Mode mode, const Field& first,
                               const Field& second, Status expected) {
            const Field batch[] = { first, second };
            auto failed = edit_named_metadata(store, mode, batch, &store);
            EXPECT_EQ(failed.status, expected);
            EXPECT_EQ(failed.failed_field, 1U);
            EXPECT_EQ(failed.added, 0U);
            EXPECT_EQ(failed.removed, 0U);
            EXPECT_EQ(text_at(store, artist), "A");
            EXPECT_EQ(text_at(store, serial), "123");
            EXPECT_EQ(store.entries().size(), 2U);
        };
        check(Mode::Add, { "IFD0:Software", "B" },
              { "EXIF:SerialNumber", "456" }, Status::AlreadyExists);
        check(Mode::Replace, { "IFD0:Artist", "B" }, { "IFD0:Software", "C" },
              Status::Missing);
        check(Mode::Remove, { "IFD0:Artist", {} }, { "IFD0:Software", {} },
              Status::Missing);
        check(Mode::Remove, { "IFD0:Artist", {} },
              { "ExifIFD:SerialNumber", "x" }, Status::InvalidRequest);
        check(Mode::Remove, { "ExifIFD:SerialNumber", {} },
              { "EXIF:BodySerialNumber", {} }, Status::InvalidRequest);
        check(Mode::Append, { "IPTC:Keywords", "blue" }, { "IFD0:Artist", "B" },
              Status::InvalidRequest);
        const Field replace[] = { { "EXIF:Artist", "Lee" } };
        const auto result = edit_named_metadata(store, Mode::Replace, replace,
                                                &store);
        ASSERT_TRUE(result.ok());
        EXPECT_EQ(result.added, 1U);
        EXPECT_EQ(result.removed, 1U);
        EXPECT_EQ(text_at(store, artist), "Lee");
        EXPECT_EQ(text_at(store, serial), "123");
        EXPECT_TRUE(any(store.entry(0U).flags, EntryFlags::Deleted));
        EXPECT_TRUE(any(store.entry(0U).flags, EntryFlags::Dirty));
        const Field remove[] = { { "IFD0:Artist", "" } };
        ASSERT_TRUE(
            edit_named_metadata(store, Mode::Remove, remove, &store).ok());
        EXPECT_TRUE(store.find_all(artist).empty());
        EXPECT_TRUE(
            edit_named_metadata(store, Mode::Add, replace, &store).ok());
        EXPECT_EQ(text_at(store, artist), "Lee");
    }

    TEST(NamedEdits, RetiresStaleDateAndGpsCompanions)
    {
        const Field fields[]
            = { { "ExifIFD:DateTimeOriginal", "2025:01:02 08:00:03.234+03:00" },
                { "GPS:GPSLatitude", "-4.5" },
                { "GPS:GPSLongitude", "40" } };
        MetaStore original;
        ASSERT_TRUE(create_named_metadata(fields, &original).ok());
        const auto date     = make_exif_tag_key_view("exififd", 0x9003U);
        const auto offset   = make_exif_tag_key_view("exififd", 0x9011U);
        const auto fraction = make_exif_tag_key_view("exififd", 0x9291U);
        const Field replace[]
            = { { "ExifIFD:DateTimeOriginal", "2026:06:03 10:11:12" },
                { "GPS:GPSLatitude", "24.5" } };
        MetaStore changed;
        const auto result = edit_named_metadata(original, Mode::Replace,
                                                replace, &changed);
        ASSERT_TRUE(result.ok())
            << metadata_named_edit_status_name(result.status);
        EXPECT_EQ(text_at(original, offset), "+03:00");
        EXPECT_EQ(text_at(original, fraction), "234");
        EXPECT_EQ(text_at(changed, date), "2026:06:03 10:11:12");
        EXPECT_TRUE(changed.find_all(offset).empty());
        EXPECT_TRUE(changed.find_all(fraction).empty());
        EXPECT_EQ(text_at(changed, make_exif_tag_key_view("gpsifd", 1U)), "N");
        const Field remove[] = { { "Composite:GPSLatitude", "" } };
        ASSERT_TRUE(
            edit_named_metadata(changed, Mode::Remove, remove, &changed).ok());
        EXPECT_TRUE(
            changed.find_all(make_exif_tag_key_view("gpsifd", 1U)).empty());
        EXPECT_TRUE(
            changed.find_all(make_exif_tag_key_view("gpsifd", 2U)).empty());
        EXPECT_EQ(text_at(changed, make_exif_tag_key_view("gpsifd", 3U)), "E");
        const Field last[] = { { "GPS:GPSLongitude", "" } };
        ASSERT_TRUE(
            edit_named_metadata(changed, Mode::Remove, last, &changed).ok());
        EXPECT_TRUE(
            changed.find_all(make_exif_tag_key_view("gpsifd", 0U)).empty());
        EXPECT_EQ(text_at(changed, date), "2026:06:03 10:11:12");
    }

    TEST(NamedEdits, AppendsAcrossMissingOrMatchingPeersInOrder)
    {
        const auto keywords = make_iptc_dataset_key_view(2U, 25U);
        auto dc             = [](std::string_view path) {
            return make_xmp_property_key_view(kDc, path);
        };
        const Field first[] = { { "IPTC:Keywords", "lake" },
                                { "IPTC:Keywords", "blue" } };
        MetaStore store;
        ASSERT_TRUE(create_named_metadata(first, &store).ok());
        MetadataNamedOptions sync;
        sync.synchronize   = true;
        const Field more[] = { { "XMP-dc:Subject", "cloud" },
                               { "XMP-dc:Subject", "blue" } };
        const auto append  = edit_named_metadata(store, Mode::Append, more,
                                                 &store, sync);
        ASSERT_TRUE(append.ok())
            << metadata_named_edit_status_name(append.status);
        EXPECT_EQ(append.added, 6U);
        EXPECT_EQ(append.removed, 0U);
        EXPECT_EQ(text_at(store, dc("subject[1]")), "lake");
        EXPECT_EQ(text_at(store, dc("subject[2]")), "blue");
        EXPECT_EQ(text_at(store, dc("subject[3]")), "cloud");
        EXPECT_EQ(text_at(store, dc("subject[4]")), "blue");
        EXPECT_EQ(text_at(store, keywords, 3U), "blue");
        const Field last[] = { { "IPTC:Keywords", "gold" } };
        const auto next = edit_named_metadata(store, Mode::Append, last, &store,
                                              sync);
        ASSERT_TRUE(next.ok());
        EXPECT_EQ(next.added, 2U);
        EXPECT_EQ(text_at(store, dc("subject[5]")), "gold");
        EXPECT_EQ(text_at(store, keywords, 4U), "gold");
        ASSERT_TRUE(
            edit_named_metadata(store, Mode::Replace, last, &store).ok());
        EXPECT_EQ(
            edit_named_metadata(store, Mode::Append, more, &store, sync).status,
            Status::IncompatibleMetadata);
        EXPECT_EQ(store.find_all(keywords).size(), 1U);
        EXPECT_EQ(text_at(store, dc("subject[1]")), "lake");
        ASSERT_TRUE(
            edit_named_metadata(store, Mode::Replace, last, &store, sync).ok());
        EXPECT_EQ(text_at(store, dc("subject[1]")), "gold");
        EXPECT_TRUE(store.find_all(dc("subject[2]")).empty());
        const Field remove[] = { { "IPTC:Keywords", "" } };
        const auto erased    = edit_named_metadata(store, Mode::Remove, remove,
                                                   &store, sync);
        EXPECT_EQ(erased.removed, 2U);
        EXPECT_TRUE(store.find_all(keywords).empty());
        EXPECT_TRUE(store.find_all(dc("subject[1]")).empty());
    }

    TEST(NamedEdits, SynchronizesOnlySelectedLanguageAndTimestamp)
    {
        const Field initial[]
            = { { "XMP-dc:Title-fr", "Ciel" },
                { "IPTC:ObjectName", "Sky" },
                { "IFD0:Artist", "Jane" },
                { "XMP-xmp:CreateDate", "2025-04-03T10:50:00Z" } };
        MetaStore store;
        ASSERT_TRUE(create_named_metadata(initial, &store).ok());
        const Field edit[]
            = { { "XMP-dc:Title", "Forest" },
                { "IPTC:By-line", "Mary" },
                { "ExifIFD:CreateDate", "2025-04-03T14:20:00+01:00" } };
        MetadataNamedOptions sync;
        sync.synchronize = true;
        auto result = edit_named_metadata(store, Mode::Replace, edit, &store,
                                          sync);
        ASSERT_TRUE(result.ok())
            << metadata_named_edit_status_name(result.status) << " "
            << result.failed_field << " "
            << metadata_named_status_name(result.named.status);
        const auto title
            = make_xmp_property_key_view(kDc, "title[@xml:lang=x-default]");
        const auto fr = make_xmp_property_key_view(kDc, "title[@xml:lang=fr]");
        EXPECT_EQ(text_at(store, title), "Forest");
        EXPECT_EQ(text_at(store, fr), "Ciel");
        EXPECT_EQ(text_at(store, make_exif_tag_key_view("ifd0", 0x013bU)),
                  "Mary");
        EXPECT_EQ(text_at(store, make_xmp_property_key_view(kDc, "creator[1]")),
                  "Mary");
        const auto mirror
            = make_xmp_property_key_view("http://ns.adobe.com/tiff/1.0/",
                                         "Artist");
        EXPECT_EQ(text_at(store, mirror), "Mary");
        EXPECT_EQ(text_at(store, make_exif_tag_key_view("exififd", 0x9012U)),
                  "+01:00");
        const Field remove[] = { { "XMP-xmp:CreateDate", "" },
                                 { "XMP-dc:Title-FR", "" } };
        ASSERT_TRUE(
            edit_named_metadata(store, Mode::Remove, remove, &store, sync).ok());
        EXPECT_EQ(text_at(store, title), "Forest");
        EXPECT_TRUE(store.find_all(fr).empty());
        EXPECT_TRUE(
            store.find_all(make_exif_tag_key_view("exififd", 0x9012U)).empty());
        EXPECT_TRUE(
            store.find_all(make_iptc_dataset_key_view(2U, 62U)).empty());
        EXPECT_TRUE(
            store.find_all(make_iptc_dataset_key_view(2U, 63U)).empty());
        const Field creator[] = { { "IFD0:Artist", "" } };
        ASSERT_TRUE(
            edit_named_metadata(store, Mode::Remove, creator, &store, sync)
                .ok());
        EXPECT_TRUE(store.find_all(mirror).empty());
        EXPECT_TRUE(
            store.find_all(make_xmp_property_key_view(kDc, "creator[1]"))
                .empty());
        EXPECT_TRUE(
            store.find_all(make_iptc_dataset_key_view(2U, 80U)).empty());
        EXPECT_EQ(text_at(store, title), "Forest");
    }

    TEST(NamedEdits, BoundsRemoveAndPreservesVersionedText)
    {
        const Field original[] = { { "ExifIFD:ExifVersion", "0300" },
                                   { "IFD0:Artist", "One" },
                                   { "ExifIFD:Photographer", "Two" } };
        MetaStore store;
        ASSERT_TRUE(create_named_metadata(original, &store).ok());
        const Field remove[] = { { "IFD0:Artist", "" } };
        EXPECT_EQ(
            edit_named_metadata(store, Mode::Remove, remove, &store).status,
            Status::IncompatibleMetadata);
        MetadataNamedOptions limits;
        limits.max_text_bytes = 10U;
        auto invalid = edit_named_metadata(store, Mode::Remove, remove, &store,
                                           limits);
        EXPECT_EQ(invalid.named.status, MetadataNamedStatus::LimitExceeded);
        EXPECT_EQ(invalid.failed_field, 0U);
        EXPECT_EQ(edit_named_metadata(store, Mode::Remove, {}, &store).status,
                  Status::InvalidRequest);
        EXPECT_EQ(edit_named_metadata(store, static_cast<Mode>(255U), remove,
                                      &store)
                      .status,
                  Status::InvalidRequest);
        EXPECT_EQ(
            edit_named_metadata(store, Mode::Remove, remove, nullptr).status,
            Status::NullOutput);
        const Field version[] = { { "ExifIFD:ExifVersion", "" } };
        EXPECT_EQ(
            edit_named_metadata(store, Mode::Remove, version, &store).status,
            Status::IncompatibleMetadata);
        EXPECT_EQ(text_at(store, make_exif_tag_key_view("ifd0", 0x013bU)),
                  "One");
    }

    using Bytes = std::vector<std::byte>;

    TEST(NamedEdits, ReplacesAndRemovesOneExifTagThenItsLastSibling)
    {
        const Field add[]     = { { "IFD0:Artist", "First" },
                                  { "ExifIFD:ExposureTime", "1/500" } };
        const Field replace[] = { { "IFD0:Artist", "Second" } };
        const Field remove[]  = { { "IFD0:Artist", "" } };
        const Field last[]    = { { "ExifIFD:ExposureTime", "" } };
        const auto exercise   = [&](const Bytes& source) {
            Bytes image;
            auto first = edit_named_metadata(source, Mode::Add, add, &image);
            ASSERT_TRUE(first.ok())
                << metadata_named_edit_status_name(first.status) << " "
                << static_cast<int>(first.transfer_status);
            EXPECT_EQ(first.added, 2U);
            const auto unchanged = image;
            auto conflict = edit_named_metadata(image, Mode::Add, add, &image);
            EXPECT_EQ(conflict.status, Status::AlreadyExists);
            EXPECT_EQ(image, unchanged);
            const auto changed = edit_named_metadata(image, Mode::Replace,
                                                       replace, &image);
            ASSERT_TRUE(changed.ok())
                << metadata_named_edit_status_name(changed.status) << " "
                << static_cast<int>(changed.transfer_status);
            EXPECT_EQ(changed.removed, 1U);
            EXPECT_EQ(changed.added, 1U);
            const auto cleared = edit_named_metadata(image, Mode::Remove,
                                                       remove, &image);
            ASSERT_TRUE(cleared.ok())
                << metadata_named_edit_status_name(cleared.status) << " "
                << static_cast<int>(cleared.transfer_status);
            const auto read = read_transfer_source_snapshot_bytes(image);
            ASSERT_EQ(read.status, TransferStatus::Ok);
            EXPECT_TRUE(read.snapshot.store
                              .find_all(make_exif_tag_key_view("ifd0", 0x013bU))
                              .empty());
            EXPECT_EQ(read.snapshot.store
                            .find_all(make_exif_tag_key_view("exififd", 0x829aU))
                            .size(),
                        1U);
            const auto erased = edit_named_metadata(image, Mode::Remove, last,
                                                      &image);
            ASSERT_TRUE(erased.ok())
                << metadata_named_edit_status_name(erased.status) << " "
                << static_cast<int>(erased.transfer_status);
            EXPECT_EQ(erased.removed, 1U);
            EXPECT_EQ(erased.added, 0U);
            const auto existing = image;
            EXPECT_EQ(
                edit_named_metadata(image, Mode::Remove, last, &image).status,
                Status::Missing);
            EXPECT_EQ(image, existing);
            EXPECT_TRUE(
                edit_named_metadata(image, Mode::Add, add, &image).ok());
        };
        for (const auto& source :
             { container_test::make_jpeg_fixture().bytes,
               container_test::make_tiff_fixture({}),
               container_test::make_tiff_fixture({ false, true, false }),
               container_test::make_png_fixture(),
               container_test::make_webp_fixture() }) {
            SCOPED_TRACE(static_cast<int>(source.front()));
            exercise(source);
        }
    }

    TEST(NamedEdits, ProtectsRecordSiblingsAndRequiresTheRootForRemoval)
    {
        const Field original[]
            = { { "XMP-iptcExt:LocationShown[1]/City", "Kyoto" },
                { "XMP-iptcExt:LocationShown[1]/CountryCode", "JPN" },
                { "XMP-dc:Title-fr", "Balade" } };
        MetaStore store;
        ASSERT_TRUE(create_named_metadata(original, &store).ok());
        const Field partial[]
            = { { "XMP-iptcExt:LocationShown[1]/City", "Osaka" } };
        const Field child[] = { { "XMP-iptcExt:LocationShown[1]/City", "" } };
        EXPECT_EQ(
            edit_named_metadata(store, Mode::Replace, partial, &store).status,
            Status::IncompatibleMetadata);
        EXPECT_EQ(edit_named_metadata(store, Mode::Remove, child, &store).status,
                  Status::InvalidRequest);
        const Field whole[] = { { "XMP-iptcExt:LocationShown", "" } };
        const auto removed  = edit_named_metadata(store, Mode::Remove, whole,
                                                  &store);
        ASSERT_TRUE(removed.ok());
        EXPECT_GE(removed.removed, 2U);
        EXPECT_EQ(text_at(store,
                          make_xmp_property_key_view(kDc,
                                                     "title[@xml:lang=fr]")),
                  "Balade");
        EXPECT_TRUE(edit_named_metadata(store, Mode::Add,
                                        std::span(original).first(2U), &store)
                        .ok());
    }

    TEST(NamedEdits, RequiresAnExactCustomSchemaForDeletingRecordArrays)
    {
        const XmpNamespacePrefix namespaces[] = { { "urn:staff", "staff" } };
        const MetadataNamedXmpField schema[]
            = { { "XMP-staff:Team", XmpContainerKind::Seq },
                { "XMP-staff:Team[]/Member" },
                { "XMP-staff:Code" } };
        MetadataNamedOptions options;
        options.xmp_namespaces = namespaces;
        options.xmp_fields     = schema;
        const Field original[] = { { "XMP-staff:Team[1]/Member", "Jo" },
                                   { "XMP-staff:Code", "A1" } };
        MetaStore store;
        ASSERT_TRUE(create_named_metadata(original, &store, options).ok());
        const Field wrong[] = { { "XMP-staff:code", "" } };
        EXPECT_EQ(edit_named_metadata(store, Mode::Remove, wrong, &store,
                                      options)
                      .named.status,
                  MetadataNamedStatus::UnknownName);
        const Field team[] = { { "XMP-staff:Team", "" } };
        options.xmp_fields = std::span(schema).first(1U);
        EXPECT_EQ(edit_named_metadata(store, Mode::Remove, team, &store, options)
                      .status,
                  Status::IncompatibleMetadata);
        options.xmp_fields = schema;
        ASSERT_TRUE(
            edit_named_metadata(store, Mode::Remove, team, &store, options)
                .ok());
        EXPECT_EQ(text_at(store,
                          make_xmp_property_key_view("urn:staff", "Code")),
                  "A1");
        EXPECT_TRUE(edit_named_metadata(store, Mode::Add,
                                        std::span(original).first(1U), &store,
                                        options)
                        .ok());
    }

    TEST(NamedEdits, PreservesFrameFactsWhenRebuildingEmbeddedExif)
    {
        // An independent EXIF packet with the YCbCrPositioning field
        // written by common editors even for a change to Artist alone.
        for (const bool big : { false, true }) {
            SCOPED_TRACE(big);
            const container_test::TiffFixtureVariant variant { false, big,
                                                               false };
            Bytes tiff(2U, big ? std::byte { 'M' } : std::byte { 'I' });
            const auto put = [&](size_t width, uint64_t n) {
                container_test::append_tiff_uint(&tiff, width, n, big);
            };
            const auto field = [&](uint16_t tag, uint16_t type,
                                   uint64_t value) {
                container_test::append_tiff_scalar_entry(&tiff, variant, tag,
                                                         type, value);
            };
            put(2U, 42U);
            put(4U, 8U);
            constexpr uint16_t count = 4U;
            put(2U, count);
            field(0x0112U, 3U, 6U);
            container_test::append_tiff_entry(&tiff, variant, 0x013bU, 2U, 4U,
                                              std::as_bytes(std::span("Lee")),
                                              0U);
            field(0x0213U, 3U, 2U);
            field(0x8769U, 4U, 8U + 2U + count * 12U + 4U);
            put(4U, 0U);
            put(2U, 3U);
            field(0xa001U, 3U, 1U);
            field(0xa002U, 4U, 27U);
            field(0xa003U, 4U, 15U);
            put(4U, 0U);

            Bytes app1 { std::byte { 0xff }, std::byte { 0xe1 } };
            container_test::append_tiff_uint(&app1, 2U, 8U + tiff.size(), true);
            container_test::append_bytes(&app1,
                                         std::as_bytes(std::span("Exif\0")));
            container_test::append_bytes(&app1, tiff);
            auto image = container_test::make_jpeg_fixture().bytes;
            image.insert(image.begin() + 2, app1.begin(), app1.end());
            for (const auto mode : { Mode::Replace, Mode::Remove }) {
                const Field artist[]
                    = { { "IFD0:Artist", mode == Mode::Replace ? "Pat" : "" } };
                const auto result = edit_named_metadata(image, mode, artist,
                                                        &image);
                ASSERT_TRUE(result.ok())
                    << metadata_named_edit_status_name(result.status);
                const auto read = read_transfer_source_snapshot_bytes(image);
                ASSERT_EQ(read.status, TransferStatus::Ok);
                const auto& store = read.snapshot.store;
                EXPECT_EQ(text_at(store,
                                  make_exif_tag_key_view("ifd0", 0x013bU)),
                          artist[0].value);
                const auto check = [&](std::string_view ifd, uint16_t tag,
                                       uint64_t expected) {
                    const auto ids = store.find_all(
                        make_exif_tag_key_view(ifd, tag));
                    ASSERT_EQ(ids.size(), 1U);
                    EXPECT_EQ(store.entry(ids[0]).value.data.u64, expected);
                };
                check("ifd0", 0x0112U, 6U);
                check("ifd0", 0x0213U, 2U);
                check("exififd", 0xa001U, 1U);
                check("exififd", 0xa002U, 27U);
                check("exififd", 0xa003U, 15U);
            }
        }
    }

    TEST(NamedEdits, RemovesDisplayFieldsOnlyFromPlainTiff)
    {
        const Field display[] = { { "IFD0:Orientation", "Rotate 90 CW" },
                                  { "IFD0:XResolution", "300" },
                                  { "IFD0:YResolution", "150" },
                                  { "IFD0:ResolutionUnit", "Inches" },
                                  { "ExifIFD:SpectralSensitivity", "Visible" } };
        const Field remove[]  = { { "IFD0:Orientation", "" },
                                  { "IFD0:XResolution", "" },
                                  { "IFD0:YResolution", "" },
                                  { "IFD0:ResolutionUnit", "" },
                                  { "ExifIFD:SpectralSensitivity", "" } };
        const Field writer[]  = { { "IFD0:Software", "Sample" } };
        for (bool big_endian : { false, true }) {
            SCOPED_TRACE(big_endian);
            auto image = container_test::make_tiff_fixture(
                { false, big_endian, false });
            ASSERT_TRUE(
                edit_named_metadata(image, Mode::Add, display, &image).ok());
            ASSERT_TRUE(
                edit_named_metadata(image, Mode::Add, writer, &image).ok());
            const auto cleared = edit_named_metadata(image, Mode::Remove,
                                                     remove, &image);
            ASSERT_TRUE(cleared.ok())
                << metadata_named_edit_status_name(cleared.status);
            EXPECT_EQ(cleared.removed, 5U);
            const auto read = read_transfer_source_snapshot_bytes(image);
            ASSERT_EQ(read.status, TransferStatus::Ok);
            EXPECT_EQ(text_at(read.snapshot.store,
                              make_exif_tag_key_view("ifd0", 0x0131U)),
                      "Sample");
            EXPECT_TRUE(
                edit_named_metadata(image, Mode::Add, display, &image).ok());
            const auto dng = container_test::make_tiff_fixture(
                { false, big_endian, true });
            constexpr uint16_t tags[] = { 0x0112U, 0x011aU, 0x011bU, 0x0128U,
                                          0x8824U };
            for (const uint16_t tag : tags) {
                SCOPED_TRACE(tag);
                PreparedTransferBundle bundle;
                bundle.target_format = TransferTargetFormat::Dng;
                if (tag == 0x8824U)
                    bundle.tiff_exif_removals.push_back(tag);
                else
                    bundle.tiff_ifd0_removals.push_back(tag);
                EXPECT_NE(plan_prepared_bundle_tiff_edit(dng, bundle).status,
                          TransferStatus::Ok);
            }
        }
    }

    TEST(NamedEdits, CommitsPngTextAndExifTogether)
    {
        const auto source  = container_test::make_png_fixture();
        const Field both[] = { { "IFD0:Artist", "Lee" },
                               { "PNG:Title", "Cliffs" },
                               { "PNG:Collection", "East" } };
        Bytes image;
        auto added = edit_named_metadata(source, Mode::Add, both, &image);
        ASSERT_TRUE(added.ok());
        EXPECT_EQ(added.added, 3U);
        const auto original   = image;
        const Field missing[] = { { "IFD0:Artist", "Pat" },
                                  { "PNG:Title-fr", "Falaises" } };
        const auto failed = edit_named_metadata(image, Mode::Replace, missing,
                                                &image);
        EXPECT_EQ(failed.status, Status::Missing);
        EXPECT_EQ(failed.failed_field, 1U);
        EXPECT_EQ(failed.removed, 0U);
        EXPECT_EQ(failed.added, 0U);
        EXPECT_EQ(image, original);
        const Field remove[] = { { "IFD0:Artist", "" },
                                 { "PNG:Title", "" },
                                 { "PNG:Collection", "" } };
        const auto erased    = edit_named_metadata(image, Mode::Remove, remove,
                                                   &image);
        ASSERT_TRUE(erased.ok());
        EXPECT_EQ(erased.removed, 3U);
        EXPECT_EQ(image, source);
    }

    TEST(NamedEdits, AppendsAndClearsActualSynchronizedKeywords)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "XMP readback requires Expat";
#else
        MetadataNamedOptions sync;
        sync.synchronize  = true;
        sync.preferred    = true;
        const Field add[] = { { "Keywords", "old" }, { "Keywords", "first" } };
        const Field append[] = { { "Keywords", "new" } };
        const Field remove[] = { { "Keywords", "" } };
        const auto exercise  = [&](const Bytes& source, bool iim) {
            Bytes image;
            auto result = edit_named_metadata(source, Mode::Add, add, &image,
                                               sync);
            ASSERT_TRUE(result.ok())
                << metadata_named_edit_status_name(result.status);
            result = edit_named_metadata(image, Mode::Append, append, &image,
                                          sync);
            ASSERT_TRUE(result.ok())
                << metadata_named_edit_status_name(result.status);
            EXPECT_EQ(result.added, iim ? 2U : 1U);
            const auto read = read_transfer_source_snapshot_bytes(image);
            ASSERT_EQ(read.status, TransferStatus::Ok);
            const auto& store = read.snapshot.store;
            EXPECT_EQ(text_at(store,
                               make_xmp_property_key_view(kDc, "subject[1]")),
                       "old");
            EXPECT_EQ(text_at(store,
                               make_xmp_property_key_view(kDc, "subject[3]")),
                       "new");
            EXPECT_EQ(store.find_all(make_iptc_dataset_key_view(2U, 25U)).size(),
                      iim ? 3U : 0U);
            const auto erased = edit_named_metadata(image, Mode::Remove, remove,
                                                     &image, sync);
            ASSERT_TRUE(erased.ok())
                << metadata_named_edit_status_name(erased.status) << " "
                << static_cast<int>(erased.transfer_status);
            EXPECT_EQ(erased.removed, iim ? 6U : 3U);
            const auto empty = read_transfer_source_snapshot_bytes(image);
            ASSERT_EQ(empty.status, TransferStatus::Ok);
            EXPECT_TRUE(
                empty.snapshot.store
                    .find_all(make_xmp_property_key_view(kDc, "subject[1]"))
                    .empty());
            EXPECT_TRUE(empty.snapshot.store
                             .find_all(make_iptc_dataset_key_view(2U, 25U))
                             .empty());
            EXPECT_TRUE(
                edit_named_metadata(image, Mode::Add, add, &image, sync).ok());
        };
        for (const auto& source : { container_test::make_jpeg_fixture().bytes,
                                    container_test::make_tiff_fixture({}),
                                    container_test::make_png_fixture(),
                                    container_test::make_webp_fixture() }) {
            SCOPED_TRACE(static_cast<int>(source.front()));
            exercise(source, source.front() == std::byte { 0xff }
                                 || source.front() == std::byte { 'I' });
        }
#endif
    }

    TEST(NamedEdits, HandlesBetweenScanCommentsAndRollsBackACarrierConflict)
    {
        auto jpeg = container_test::make_jpeg_fixture().bytes;
        const Bytes later { std::byte { 0xff }, std::byte { 0xfe },
                            std::byte { 0 }, std::byte { 3 },
                            std::byte { 'x' } };
        jpeg.insert(jpeg.end() - 2, later.begin(), later.end());
        const auto original    = jpeg;
        const Field conflict[] = { { "IFD0:Artist", "Would change" },
                                   { "JPEG:Comment", "later" } };
        auto failed = edit_named_metadata(jpeg, Mode::Add, conflict, &jpeg);
        EXPECT_EQ(failed.status, Status::AlreadyExists);
        EXPECT_EQ(failed.failed_field, 1U);
        EXPECT_EQ(failed.added, 0U);
        EXPECT_EQ(jpeg, original);
        const Field extra[] = { { "File:Comment", "third" } };
        auto result = edit_named_metadata(jpeg, Mode::Append, extra, &jpeg);
        ASSERT_TRUE(result.ok())
            << metadata_named_edit_status_name(result.status);
        EXPECT_EQ(result.added, 1U);
        EXPECT_EQ(result.removed, 0U);
        auto expected = original;
        Bytes frames;
        ASSERT_TRUE(
            create_metadata_text_frames(ContainerFormat::Jpeg, extra, &frames)
                .ok());
        expected.insert(expected.end() - 2, frames.begin(), frames.end());
        EXPECT_EQ(jpeg, expected);
        result = edit_named_metadata(jpeg, Mode::Replace, extra, &jpeg);
        ASSERT_TRUE(result.ok());
        EXPECT_EQ(result.removed, 3U);
        const Field erase[] = { { "JPEG:Comment", "" } };
        result = edit_named_metadata(jpeg, Mode::Remove, erase, &jpeg);
        ASSERT_TRUE(result.ok());
        EXPECT_EQ(result.removed, 1U);
        auto clean = container_test::make_jpeg_fixture();
        clean.bytes.erase(clean.bytes.begin() + 2,
                          clean.bytes.begin()
                              + static_cast<std::ptrdiff_t>(clean.scan_offset));
        EXPECT_EQ(jpeg, clean.bytes);
    }

}  // namespace
}  // namespace openmeta
