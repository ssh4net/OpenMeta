// SPDX-License-Identifier: Apache-2.0

#include "metadata_container_test_fixture.h"
#include "openmeta/metadata_create_only.h"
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
        constexpr XmpNamespacePrefix namespaces[] = { { "urn:lab", "lab" } };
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
