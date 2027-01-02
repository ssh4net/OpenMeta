// SPDX-License-Identifier: Apache-2.0

#include "metadata_container_test_fixture.h"
#include "openmeta/metadata_create_only.h"
#include "openmeta/metadata_transfer.h"
#include "openmeta/xmp_structure.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    using Field  = MetadataAssignment;
    using Status = MetadataNamedStatus;
    using View   = std::string_view;

    constexpr View kDc   = "http://purl.org/dc/elements/1.1/";
    constexpr View kExt  = "http://iptc.org/std/Iptc4xmpExt/2008-02-29/";
    constexpr View kPlus = "http://ns.useplus.org/ldf/xmp/1.0/";
    constexpr View kExif      = "http://ns.adobe.com/exif/1.0/";
    constexpr View kPlusVocab = "http://ns.useplus.org/ldf/vocab/";

    static View text(const MetaStore& store, View uri, View path)
    {
        const auto hits = store.find_all(make_xmp_property_key_view(uri, path));
        if (hits.size() != 1U)
            return {};
        const auto& value = store.entry(hits.front()).value;
        if (value.kind != MetaValueKind::Text)
            return {};
        const auto raw = store.arena().span(value.data.span);
        return { reinterpret_cast<const char*>(raw.data()), raw.size() };
    }

    static std::string portable_xmp(const MetaStore& store)
    {
        XmpPortableOptions options;
        options.include_existing_xmp = true;
        const auto measure           = dump_xmp_portable(store, {}, options);
        if (measure.status != XmpDumpStatus::OutputTruncated)
            return {};
        std::vector<std::byte> bytes(static_cast<size_t>(measure.needed));
        if (dump_xmp_portable(store, bytes, options).status
            != XmpDumpStatus::Ok)
            return {};
        return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
    }

    static void expect_unchanged(std::span<const Field> fields, Status status,
                                 uint32_t index,
                                 const MetadataNamedOptions& options = {})
    {
        MetaStore output;
        constexpr Field seed[] = { { "XMP-dc:Title", "original" } };
        ASSERT_TRUE(create_named_metadata(seed, &output).ok());
        const auto result = create_named_metadata(fields, &output, options);
        EXPECT_EQ(result.status, status)
            << metadata_named_status_name(result.status);
        EXPECT_EQ(result.failed_field, index);
        EXPECT_EQ(result.entries_created, 0U);
        EXPECT_EQ(output.entries().size(), 1U);
        EXPECT_EQ(text(output, kDc, "title[@xml:lang=x-default]"), "original");
    }

    static const MetadataNamedTag* find_tag(View name)
    {
        for (const auto& tag : metadata_creation_tags())
            if (tag.name == name)
                return &tag;
        return nullptr;
    }

    TEST(NamedRecords, PublishesCanonicalLeafDescriptorsAndKeepsLicensee)
    {
        const auto* creator = find_tag(
            "XMP-iptcExt:ArtworkOrObject[]/AOCreator");
        ASSERT_NE(creator, nullptr);
        EXPECT_EQ(creator->type, "seq");
        EXPECT_TRUE(creator->repeatable);

        const auto* creator_id = find_tag(
            "XMP-iptcExt:ArtworkOrObject[]/AOCreatorId");
        ASSERT_NE(creator_id, nullptr);
        EXPECT_EQ(creator_id->type, "seq");
        EXPECT_TRUE(creator_id->repeatable);

        const auto* licensee = find_tag("XMP-plus:Licensee[]/LicenseeName");
        ASSERT_NE(licensee, nullptr);
        EXPECT_EQ(licensee->type, "text");

        const auto* registry_org = find_tag(
            "XMP-iptcExt:RegistryId[]/RegOrgId");
        ASSERT_NE(registry_org, nullptr);
        EXPECT_EQ(registry_org->type, "text");
        const auto* registry_item = find_tag(
            "XMP-iptcExt:RegistryId[]/RegItemId");
        ASSERT_NE(registry_item, nullptr);
        EXPECT_EQ(registry_item->type, "text");
        const auto* registry_role = find_tag(
            "XMP-iptcExt:RegistryId[]/RegEntryRole");
        ASSERT_NE(registry_role, nullptr);
        EXPECT_EQ(registry_role->type, "uri");
    }

    TEST(NamedRecords, PublishesAllTwentyLocationAndLicensorMembers)
    {
        constexpr View names[] = {
            "XMP-iptcExt:LocationCreated[]/exif:GPSAltitude",
            "XMP-iptcExt:LocationCreated[]/exif:GPSAltitudeRef",
            "XMP-iptcExt:LocationCreated[]/exif:GPSLatitude",
            "XMP-iptcExt:LocationCreated[]/exif:GPSLongitude",
            "XMP-iptcExt:LocationCreated[]/xmp:Identifier",
            "XMP-iptcExt:LocationShown[]/exif:GPSAltitude",
            "XMP-iptcExt:LocationShown[]/exif:GPSAltitudeRef",
            "XMP-iptcExt:LocationShown[]/exif:GPSLatitude",
            "XMP-iptcExt:LocationShown[]/exif:GPSLongitude",
            "XMP-iptcExt:LocationShown[]/xmp:Identifier",
            "XMP-plus:Licensor[]/LicensorCity",
            "XMP-plus:Licensor[]/LicensorCountry",
            "XMP-plus:Licensor[]/LicensorExtendedAddress",
            "XMP-plus:Licensor[]/LicensorPostalCode",
            "XMP-plus:Licensor[]/LicensorRegion",
            "XMP-plus:Licensor[]/LicensorStreetAddress",
            "XMP-plus:Licensor[]/LicensorTelephone1",
            "XMP-plus:Licensor[]/LicensorTelephone2",
            "XMP-plus:Licensor[]/LicensorTelephoneType1",
            "XMP-plus:Licensor[]/LicensorTelephoneType2",
        };
        static_assert(sizeof(names) / sizeof(names[0]) == 20U);
        for (const View name : names)
            ASSERT_NE(find_tag(name), nullptr) << name;

        EXPECT_EQ(find_tag(names[0])->type, "metres");
        EXPECT_EQ(find_tag(names[1])->type, "reference");
        EXPECT_EQ(find_tag(names[2])->type, "degrees");
        EXPECT_EQ(find_tag(names[3])->type, "degrees");
        EXPECT_EQ(find_tag(names[4])->type, "uri");
        EXPECT_TRUE(find_tag(names[4])->repeatable);
        EXPECT_EQ(find_tag(names[16])->type, "text");
        EXPECT_EQ(find_tag(names[18])->type, "uri");
    }

    TEST(NamedRecords, WritesTypedLocationMembersAndLicensorTelephonePairs)
    {
        constexpr Field fields[] = {
            { "XMP-iptcExt:LocationCreated[1]/LocationId",
              "urn:example:location:legacy" },
            { "XMP-iptcExt:LocationCreated[1]/exif:GPSLatitude", "12.25" },
            { "XMP-iptcExt:LocationCreated[1]/exif:GPSLongitude", "-34.5" },
            { "XMP-iptcExt:LocationCreated[1]/exif:GPSAltitude", "106.25" },
            { "XMP-iptcExt:LocationCreated[1]/exif:GPSAltitudeRef", "0" },
            { "XMP-iptcExt:LocationCreated[1]/xmp:Identifier",
              "urn:example:location:new-1" },
            { "XMP-iptcExt:LocationCreated[1]/xmp:Identifier",
              "urn:example:location:new-2" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLatitude", "35,48.125N" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLongitude",
              "139,34,55.25E" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSAltitude", "8.5" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSAltitudeRef", "1" },
            { "XMP-iptcExt:LocationShown[1]/xmp:Identifier",
              "https://example.org/location/shown" },
            { "XMP-plus:Licensor[1]/LicensorCity", "Example City" },
            { "XMP-plus:Licensor[1]/LicensorCountry", "Example Country" },
            { "XMP-plus:Licensor[1]/LicensorTelephone1", "+12025550101" },
            { "XMP-plus:Licensor[1]/LicensorTelephoneType1",
              "http://ns.useplus.org/ldf/vocab/work" },
            { "XMP-plus:Licensor[1]/LicensorTelephone2", "+12025550102" },
            { "XMP-plus:Licensor[1]/LicensorTelephoneType2",
              "http://ns.useplus.org/ldf/vocab/pager" },
        };
        MetaStore store;
        const auto result = create_named_metadata(fields, &store);
        ASSERT_TRUE(result.ok()) << metadata_named_status_name(result.status)
                                 << " " << result.failed_field;

        EXPECT_EQ(text(store, kExt, "LocationCreated[1]/exif:GPSLatitude"),
                  "12,15,0N");
        EXPECT_EQ(text(store, kExt, "LocationCreated[1]/exif:GPSLongitude"),
                  "34,30,0W");
        EXPECT_EQ(text(store, kExt, "LocationCreated[1]/exif:GPSAltitude"),
                  "425/4");
        EXPECT_EQ(text(store, kExt, "LocationCreated[1]/exif:GPSAltitudeRef"),
                  "0");
        EXPECT_EQ(text(store, kExt, "LocationCreated[1]/LocationId[1]"),
                  "urn:example:location:legacy");
        EXPECT_EQ(text(store, kExt, "LocationCreated[1]/xmp:Identifier[1]"),
                  "urn:example:location:new-1");
        EXPECT_EQ(text(store, kExt, "LocationCreated[1]/xmp:Identifier[2]"),
                  "urn:example:location:new-2");
        EXPECT_EQ(text(store, kPlus, "Licensor[1]/LicensorTelephoneType1"),
                  "http://ns.useplus.org/ldf/vocab/work");
        EXPECT_EQ(text(store, kPlus, "Licensor[1]/LicensorTelephoneType2"),
                  "http://ns.useplus.org/ldf/vocab/pager");

        const std::string packet = portable_xmp(store);
        ASSERT_FALSE(packet.empty());
        EXPECT_NE(packet.find("xmlns:exif=\"" + std::string(kExif) + "\""),
                  View::npos);
        EXPECT_NE(packet.find("<exif:GPSLatitude>12,15,0N</exif:GPSLatitude>"),
                  View::npos);
        EXPECT_NE(packet.find("<plus:LicensorTelephoneType2>"
                              "http://ns.useplus.org/ldf/vocab/pager"
                              "</plus:LicensorTelephoneType2>"),
                  View::npos);
        const size_t identifier = packet.find("<xmp:Identifier>");
        ASSERT_NE(identifier, View::npos);
        const size_t identifier_bag = packet.find("<rdf:Bag>", identifier);
        const size_t identifier_end = packet.find("</xmp:Identifier>",
                                                  identifier);
        ASSERT_NE(identifier_bag, View::npos);
        ASSERT_NE(identifier_end, View::npos);
        EXPECT_LT(identifier_bag, identifier_end);
    }

    TEST(NamedRecords, AcceptsAllCanonicalPlusTelephoneTypeUris)
    {
        constexpr Field fields[] = {
            { "XMP-plus:Licensor[1]/LicensorTelephone1", "+12025550101" },
            { "XMP-plus:Licensor[1]/LicensorTelephoneType1",
              "http://ns.useplus.org/ldf/vocab/work" },
            { "XMP-plus:Licensor[1]/LicensorTelephone2", "+12025550102" },
            { "XMP-plus:Licensor[1]/LicensorTelephoneType2",
              "http://ns.useplus.org/ldf/vocab/home" },
            { "XMP-plus:Licensor[2]/LicensorTelephone1", "+12025550103" },
            { "XMP-plus:Licensor[2]/LicensorTelephoneType1",
              "http://ns.useplus.org/ldf/vocab/cell" },
            { "XMP-plus:Licensor[2]/LicensorTelephone2", "+12025550104" },
            { "XMP-plus:Licensor[2]/LicensorTelephoneType2",
              "http://ns.useplus.org/ldf/vocab/fax" },
            { "XMP-plus:Licensor[3]/LicensorTelephone1", "+12025550105" },
            { "XMP-plus:Licensor[3]/LicensorTelephoneType1",
              "http://ns.useplus.org/ldf/vocab/pager" },
        };
        MetaStore store;
        const auto result = create_named_metadata(fields, &store);
        ASSERT_TRUE(result.ok()) << metadata_named_status_name(result.status)
                                 << " " << result.failed_field;
        EXPECT_EQ(text(store, kPlus, "Licensor[2]/LicensorTelephoneType2"),
                  std::string(kPlusVocab) + "fax");
        const std::string packet = portable_xmp(store);
        ASSERT_FALSE(packet.empty());
        EXPECT_NE(packet.find("<plus:LicensorTelephoneType2>"
                              "http://ns.useplus.org/ldf/vocab/fax"
                              "</plus:LicensorTelephoneType2>"),
                  View::npos);
    }

    TEST(NamedRecords, PreservesDecimalCoordinateLimitsAndNegativeZero)
    {
        constexpr Field exact[] = {
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLatitude",
              "0.000000000001" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLongitude", "180" },
        };
        MetaStore store;
        const auto result = create_named_metadata(exact, &store);
        ASSERT_TRUE(result.ok()) << metadata_named_status_name(result.status)
                                 << " " << result.failed_field;
        EXPECT_EQ(text(store, kExt, "LocationShown[1]/exif:GPSLatitude"),
                  "0,0,0.0000000036N");
        EXPECT_EQ(text(store, kExt, "LocationShown[1]/exif:GPSLongitude"),
                  "180,0,0E");

        constexpr Field negative_zero[] = {
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLatitude", "-0" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLongitude", "0" },
        };
        MetaStore negative_store;
        const auto negative = create_named_metadata(negative_zero,
                                                    &negative_store);
        ASSERT_TRUE(negative.ok())
            << metadata_named_status_name(negative.status) << " "
            << negative.failed_field;
        EXPECT_EQ(text(negative_store, kExt,
                       "LocationShown[1]/exif:GPSLatitude"),
                  "0,0,0S");

        constexpr Field too_precise[] = {
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLatitude", "1/4294967295" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLongitude", "0" },
        };
        expect_unchanged(too_precise, Status::OutOfRange, 0U);
        constexpr Field denominator_overflow[] = {
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLatitude", "1/4294967296" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLongitude", "0" },
        };
        expect_unchanged(denominator_overflow, Status::OutOfRange, 0U);
    }

    TEST(NamedRecords, KeepsCustomGpsNamedLeavesUnderTheirOwnSchema)
    {
        const XmpNamespacePrefix namespaces[]    = { { "urn:lab", "lab" } };
        constexpr MetadataNamedXmpField schema[] = {
            { "XMP-lab:LocationShown", XmpContainerKind::Bag },
            { "XMP-lab:LocationShown[]/exif:GPSLatitude" },
        };
        MetadataNamedOptions options;
        options.xmp_namespaces   = namespaces;
        options.xmp_fields       = schema;
        constexpr Field fields[] = {
            { "XMP-lab:LocationShown[1]/exif:GPSLatitude", "custom text" },
        };
        MetaStore store;
        const auto result = create_named_metadata(fields, &store, options);
        ASSERT_TRUE(result.ok()) << metadata_named_status_name(result.status)
                                 << " " << result.failed_field;
        EXPECT_EQ(text(store, "urn:lab", "LocationShown[1]/exif:GPSLatitude"),
                  "custom text");
    }

    TEST(NamedRecords, EmbedsAndReadsBackTypedLocationAndLicensorMembers)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "XMP readback requires Expat";
#else
        constexpr Field fields[] = {
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLatitude", "35,48.125N" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLongitude",
              "139,34,55.25E" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSAltitude", "106.25" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSAltitudeRef", "1" },
            { "XMP-iptcExt:LocationShown[1]/xmp:Identifier",
              "urn:example:location:embedded" },
            { "XMP-plus:Licensor[1]/LicensorTelephone1", "+12025550101" },
            { "XMP-plus:Licensor[1]/LicensorTelephoneType1",
              "http://ns.useplus.org/ldf/vocab/fax" },
        };
        const auto fixture = container_test::make_jpeg_fixture();
        std::vector<std::byte> output;
        const auto created = create_missing_metadata(fixture.bytes, fields,
                                                     &output);
        ASSERT_TRUE(created.ok())
            << metadata_create_only_status_name(created.status);

        const auto read = read_transfer_source_snapshot_bytes(output);
        ASSERT_EQ(read.status, TransferStatus::Ok);
        EXPECT_EQ(text(read.snapshot.store, kExt,
                       "LocationShown[1]/exif:GPSLatitude"),
                  "35,48.125N");
        EXPECT_EQ(text(read.snapshot.store, kExt,
                       "LocationShown[1]/exif:GPSAltitude"),
                  "425/4");
        EXPECT_EQ(text(read.snapshot.store, kExt,
                       "LocationShown[1]/exif:GPSAltitudeRef"),
                  "1");
        EXPECT_EQ(text(read.snapshot.store, kExt,
                       "LocationShown[1]/xmp:Identifier[1]"),
                  "urn:example:location:embedded");
        EXPECT_EQ(text(read.snapshot.store, kPlus,
                       "Licensor[1]/LicensorTelephoneType1"),
                  "http://ns.useplus.org/ldf/vocab/fax");
#endif
    }

    TEST(NamedRecords, RejectsMalformedOrUnpairedLocationAndLicensorMembers)
    {
        constexpr Field latitude_only[] = {
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLatitude", "35,48.125N" },
        };
        expect_unchanged(latitude_only, Status::InvalidValue, 0U);
        constexpr Field altitude_only[] = {
            { "XMP-iptcExt:LocationShown[1]/exif:GPSAltitude", "12" },
        };
        expect_unchanged(altitude_only, Status::InvalidValue, 0U);
        constexpr Field bad_decimal_limit[] = {
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLatitude", "90.001" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLongitude", "0" },
        };
        expect_unchanged(bad_decimal_limit, Status::OutOfRange, 0U);
        constexpr Field bad_dms_limit[] = {
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLatitude", "90,0.01N" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLongitude", "0,0E" },
        };
        expect_unchanged(bad_dms_limit, Status::InvalidValue, 0U);
        constexpr Field bad_coordinate_shape[] = {
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLatitude", "35,60N" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLongitude", "0,0E" },
        };
        expect_unchanged(bad_coordinate_shape, Status::InvalidValue, 0U);
        constexpr Field bad_altitude[] = {
            { "XMP-iptcExt:LocationShown[1]/exif:GPSAltitude", "1e3" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSAltitudeRef", "0" },
        };
        expect_unchanged(bad_altitude, Status::InvalidValue, 0U);
        constexpr Field altitude_overflow[] = {
            { "XMP-iptcExt:LocationShown[1]/exif:GPSAltitude", "4294967296" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSAltitudeRef", "0" },
        };
        expect_unchanged(altitude_overflow, Status::OutOfRange, 0U);
        constexpr Field bad_altitude_ref[] = {
            { "XMP-iptcExt:LocationShown[1]/exif:GPSAltitude", "1" },
            { "XMP-iptcExt:LocationShown[1]/exif:GPSAltitudeRef", "2" },
        };
        expect_unchanged(bad_altitude_ref, Status::InvalidValue, 1U);
        constexpr Field bad_identifier[] = {
            { "XMP-iptcExt:LocationShown[1]/xmp:Identifier", "not-a-uri" },
        };
        expect_unchanged(bad_identifier, Status::InvalidValue, 0U);
        constexpr Field unpaired_phone[] = {
            { "XMP-plus:Licensor[1]/LicensorTelephoneType1",
              "http://ns.useplus.org/ldf/vocab/work" },
        };
        expect_unchanged(unpaired_phone, Status::InvalidValue, 0U);
        constexpr Field bad_phone_type[] = {
            { "XMP-plus:Licensor[1]/LicensorTelephone1", "+12025550101" },
            { "XMP-plus:Licensor[1]/LicensorTelephoneType1",
              "http://ns.useplus.org/ldf/vocab/email" },
        };
        expect_unchanged(bad_phone_type, Status::InvalidValue, 1U);

        constexpr Field split_records[] = {
            { "XMP-iptcExt:LocationShown[1]/exif:GPSLatitude", "35,0N" },
            { "XMP-iptcExt:LocationShown[2]/exif:GPSLongitude", "139,0E" },
        };
        expect_unchanged(split_records, Status::InvalidValue, 0U);
    }

    TEST(NamedRecords, HandlesNestedTermsAndParentLeafOrdering)
    {
        constexpr Field fields[] = {
            { "XMP-plus:ImageCreator[2]/ImageCreatorID", "creator-id-2" },
            { "XMP-plus:Licensor[2]/LicensorURL", "https://licensor.example/2" },
            { "XMP-iptcExt:ArtworkOrObject[1]/AOTitle-fr", "Objet" },
            { "XMP-iptcExt:AboutCvTerm[1]/CvTermName-en", "Painting" },
            { "XMP-plus:CopyrightOwner[1]/CopyrightOwnerName", "Owner" },
            { "XMP-iptcExt:ArtworkOrObject[1]/AODateCreated", "2024-06-07" },
            { "XMP-plus:ImageCreator[1]/ImageCreatorName", "First creator" },
            { "XMP-plus:Licensor[1]/LicensorName", "First licensor" },
            { "XMP-iptcExt:PersonInImageWDetails[1]/PersonCharacteristic[1]/CvTermName-en",
              "Painter" },
            { "XMP-iptcExt:AboutCvTerm[1]/CvTermId",
              "https://cv.example/painting" },
            { "XMP-iptcExt:ArtworkOrObject[1]/AOCreator", "Ada" },
            { "XMP-plus:CopyrightOwner[1]/CopyrightOwnerID", "owner-id" },
            { "XMP-iptcExt:PersonInImageWDetails[1]/PersonCharacteristic[1]/CvTermId",
              "https://cv.example/painter" },
            { "XMP-plus:ImageCreator[1]/ImageCreatorID", "creator-id-1" },
            { "XMP-iptcExt:ArtworkOrObject[1]/AOCreatorId",
              "https://id.example/creator/ada" },
            { "XMP-iptcExt:ArtworkOrObject[1]/AOCreator", "Grace" },
            { "XMP-plus:ImageCreator[2]/ImageCreatorName", "Second creator" },
            { "XMP-plus:Licensor[2]/LicensorName", "Second licensor" },
            { "XMP-iptcExt:PersonInImageWDetails[1]/PersonName-en", "Lee" },
        };
        MetaStore store;
        const auto result = create_named_metadata(fields, &store);
        ASSERT_TRUE(result.ok()) << metadata_named_status_name(result.status)
                                 << " " << result.failed_field;

        EXPECT_EQ(text(store, kExt, "ArtworkOrObject[1]/AOTitle[@xml:lang=fr]"),
                  "Objet");
        EXPECT_EQ(text(store, kExt, "ArtworkOrObject[1]/AODateCreated"),
                  "2024-06-07");
        EXPECT_EQ(text(store, kExt, "ArtworkOrObject[1]/AOCreator[1]"), "Ada");
        EXPECT_EQ(text(store, kExt, "ArtworkOrObject[1]/AOCreator[2]"),
                  "Grace");
        EXPECT_EQ(text(store, kExt, "ArtworkOrObject[1]/AOCreatorId[1]"),
                  "https://id.example/creator/ada");
        EXPECT_EQ(text(store, kExt, "AboutCvTerm[1]/CvTermId"),
                  "https://cv.example/painting");
        EXPECT_EQ(
            text(store, kExt,
                 "PersonInImageWDetails[1]/PersonCharacteristic[1]/CvTermId"),
            "https://cv.example/painter");
        EXPECT_EQ(text(store, kPlus, "CopyrightOwner[1]/CopyrightOwnerName"),
                  "Owner");
        EXPECT_EQ(text(store, kPlus, "ImageCreator[2]/ImageCreatorID"),
                  "creator-id-2");
        EXPECT_EQ(text(store, kPlus, "Licensor[2]/LicensorURL"),
                  "https://licensor.example/2");

        const std::string packet = portable_xmp(store);
        ASSERT_FALSE(packet.empty());
        EXPECT_NE(packet.find("<Iptc4xmpExt:PersonCharacteristic>"),
                  View::npos);
        EXPECT_NE(packet.find("xml:lang=\"en\">Painter</rdf:li>"), View::npos);
        const size_t licensor = packet.find("<plus:Licensor>");
        ASSERT_NE(licensor, View::npos);
        const size_t seq = packet.find("<rdf:Seq>", licensor);
        const size_t bag = packet.find("<rdf:Bag>", licensor);
        ASSERT_NE(seq, View::npos);
        EXPECT_TRUE(bag == View::npos || seq < bag);
    }

    TEST(NamedRecords, ProtectsTheWholePersonListDuringLaterCreation)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "XMP readback requires Expat";
#else
        constexpr Field fields[] = {
            { "XMP-iptcExt:PersonInImageWDetails[1]/PersonCharacteristic[1]/CvTermId",
              "urn:role:1" },
            { "XMP-iptcExt:PersonInImageWDetails[1]/PersonCharacteristic[1]/CvTermName",
              "Author" },
        };
        const auto fixture = container_test::make_jpeg_fixture();
        std::vector<std::byte> first;
        const auto created = create_missing_metadata(fixture.bytes, fields,
                                                     &first);
        ASSERT_TRUE(created.ok())
            << metadata_create_only_status_name(created.status);
        const Field more[] = {
            { "XMP-iptcExt:PersonInImageWDetails[1]/PersonName", "Pat" },
        };
        std::vector<std::byte> after;
        const auto kept = create_missing_metadata(first, more, &after);
        ASSERT_TRUE(kept.ok()) << metadata_create_only_status_name(kept.status);
        EXPECT_EQ(kept.created, 0U);
        EXPECT_EQ(kept.preserved, 2U);
        EXPECT_EQ(kept.rejected, 1U);
        EXPECT_EQ(first, after);
#endif
    }

    TEST(NamedRecords, RequiresTermAndContributorMembersAfterAllFields)
    {
        constexpr Field missing_term[] = {
            { "XMP-iptcExt:Genre[1]/CvTermName-en", "Portrait" },
        };
        expect_unchanged(missing_term, Status::InvalidValue, 0U);

        constexpr Field missing_contributor_id[] = {
            { "XMP-iptcExt:Contributor[1]/Name-en", "Contributor" },
            { "XMP-dc:Title", "Later assignment" },
        };
        expect_unchanged(missing_contributor_id, Status::InvalidValue, 0U);

        constexpr Field fields[] = {
            { "XMP-iptcExt:Contributor[1]/Name-fr", "Collaboratrice" },
            { "XMP-iptcExt:Contributor[1]/xmp:Identifier", "urn:people:lee" },
            { "XMP-iptcExt:Contributor[1]/Role", "editor" },
            { "XMP-iptcExt:Contributor[1]/xmp:Identifier", "urn:people:lee-2" },
        };
        MetaStore store;
        const auto result = create_named_metadata(fields, &store);
        ASSERT_TRUE(result.ok()) << metadata_named_status_name(result.status)
                                 << " " << result.failed_field;
        EXPECT_EQ(text(store, kExt, "Contributor[1]/xmp:Identifier[1]"),
                  "urn:people:lee");
        EXPECT_EQ(text(store, kExt, "Contributor[1]/xmp:Identifier[2]"),
                  "urn:people:lee-2");
    }

    TEST(NamedRecords, UnrelatedNamespaceCannotCompleteRequiredGenre)
    {
        const XmpNamespacePrefix namespaces[]     = { { "urn:lab", "lab" } };
        constexpr MetadataNamedXmpField schema[]  = {
            { "XMP-lab:Genre", XmpContainerKind::Bag },
            { "XMP-lab:Genre[]/CvTermId" },
        };
        MetadataNamedOptions options;
        options.xmp_namespaces = namespaces;
        options.xmp_fields     = schema;

        constexpr Field built_in_first[] = {
            { "XMP-iptcExt:Genre[1]/CvTermName-en", "Portrait" },
            { "XMP-lab:Genre[1]/CvTermId", "urn:custom:term" },
        };
        expect_unchanged(built_in_first, Status::InvalidValue, 0U, options);

        constexpr Field custom_first[] = {
            { "XMP-lab:Genre[1]/CvTermId", "urn:custom:term" },
            { "XMP-iptcExt:Genre[1]/CvTermName-en", "Portrait" },
        };
        expect_unchanged(custom_first, Status::InvalidValue, 1U, options);
    }

    TEST(NamedRecords, RequiresBothRegistryIdentifiers)
    {
        constexpr Field missing_org[] = {
            { "XMP-iptcExt:RegistryId[1]/RegItemId", "item-17" },
        };
        expect_unchanged(missing_org, Status::InvalidValue, 0U);

        constexpr Field missing_item[] = {
            { "XMP-iptcExt:RegistryId[1]/RegOrgId", "registry-org" },
        };
        expect_unchanged(missing_item, Status::InvalidValue, 0U);

        constexpr Field fields[] = {
            { "XMP-iptcExt:RegistryId[1]/RegItemId", "item-17" },
            { "XMP-iptcExt:RegistryId[1]/RegEntryRole",
              "https://registry.example/role" },
            { "XMP-iptcExt:RegistryId[1]/RegOrgId", "registry-org" },
        };
        MetaStore store;
        const auto result = create_named_metadata(fields, &store);
        ASSERT_TRUE(result.ok()) << metadata_named_status_name(result.status)
                                 << " " << result.failed_field;
        EXPECT_EQ(text(store, kExt, "RegistryId[1]/RegOrgId"), "registry-org");
        EXPECT_EQ(text(store, kExt, "RegistryId[1]/RegItemId"), "item-17");
        EXPECT_EQ(text(store, kExt, "RegistryId[1]/RegEntryRole"),
                  "https://registry.example/role");
    }

    TEST(NamedRecords, EnforcesPlusRecordLimitsAndDateShapeAtomically)
    {
        constexpr Field too_many[] = {
            { "XMP-plus:ImageSupplier[1]/ImageSupplierName", "One" },
            { "XMP-plus:ImageSupplier[2]/ImageSupplierName", "Two" },
        };
        expect_unchanged(too_many, Status::OutOfRange, 1U);

        constexpr Field too_many_licensors[] = {
            { "XMP-plus:Licensor[1]/LicensorName", "One" },
            { "XMP-plus:Licensor[2]/LicensorName", "Two" },
            { "XMP-plus:Licensor[3]/LicensorName", "Three" },
            { "XMP-plus:Licensor[4]/LicensorName", "Four" },
        };
        expect_unchanged(too_many_licensors, Status::OutOfRange, 3U);

        constexpr Field invalid_date[] = {
            { "XMP-iptcExt:ArtworkOrObject[1]/AODateCreated", "2024-99-07" },
        };
        expect_unchanged(invalid_date, Status::InvalidValue, 0U);
    }

}  // namespace
}  // namespace openmeta
