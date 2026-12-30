// SPDX-License-Identifier: Apache-2.0

#include "metadata_container_test_fixture.h"
#include "openmeta/metadata_create_only.h"
#include "openmeta/xmp_decode.h"
#include "openmeta/xmp_structure.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace openmeta {
namespace {

    using Field  = MetadataAssignment;
    using Shape  = MetadataNamedXmpField;
    using Kind   = XmpContainerKind;
    using Status = MetadataNamedStatus;
    using Bytes  = std::vector<std::byte>;
    using View   = std::string_view;

    constexpr View kLab = "urn:lab";
    constexpr View kDc  = "http://purl.org/dc/elements/1.1/";
    constexpr View kExt = "http://iptc.org/std/Iptc4xmpExt/2008-02-29/";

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

    static View bytes_view(const Bytes& bytes)
    {
        return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
    }

    static void expect_unchanged(std::span<const Field> fields,
                                 const MetadataNamedOptions& options,
                                 Status status, uint32_t index)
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

    TEST(NamedXmp, OwnsNestedFieldsAndOrdersRecordsAndAlternatives)
    {
        XmpNamespacePrefix namespaces[] = { { "urn:lab", "lab" },
                                            { "urn:staff", "staff" },
                                            { "urn:unused", "other" } };
        constexpr Shape schema[]        = {
            { "XMP-lab:Team", Kind::Struct },
            { "XMP-lab:Team/People", Kind::Seq },
            { "XMP-lab:Team/People[]/staff:Name" },
            { "XMP-lab:Team/People[]/Roles", Kind::Bag },
            { "XMP-lab:Team/People[]/?rdf:type" },
            { "XMP-lab:Team/Title", Kind::LangAlt },
            { "XMP-other:Unused" },
        };
        MetadataNamedOptions options;
        options.xmp_fields     = schema;
        options.xmp_namespaces = namespaces;
        std::string name       = "  Lee & Co  ";
        const Field fields[]   = {
            { "XMP-lab:Team/People[2]/staff:Name", "Kim" },
            { "XMP-dc:Creator", "First" },
            { "XMP-lab:Team/People[1]/staff:Name", name },
            { "XMP-lab:Team/People[1]/?rdf:type", "Lead" },
            { "XMP-lab:Team/People[1]/Roles", "Host" },
            { "XMP-lab:Team/Title-it", "Sera" },
            { "XMP-lab:Team/People[1]/Roles", "Host" },
            { "XMP-lab:Team/Title-X-DEFAULT", "Evening" },
            { "XMP-dc:Creator", "Second" },
        };
        MetaStore store;
        const auto result = create_named_metadata(fields, &store, options);
        ASSERT_TRUE(result.ok()) << metadata_named_status_name(result.status)
                                 << " " << result.failed_field;
        name.assign("changed");
        namespaces[0].uri = "urn:different";
        EXPECT_EQ(text(store, kLab,
                       "Team/People[1]/nsu_75726e3a7374616666:Name"),
                  "  Lee & Co  ");
        EXPECT_EQ(text(store, kLab, "Team/People[1]/Roles[2]"), "Host");
        EXPECT_EQ(text(store, kLab, "Team/People[1]/?rdf:type"), "Lead");
        EXPECT_EQ(text(store, kDc, "creator[2]"), "Second");
        const auto seq = store.find_all(
            make_xmp_property_key_view(kLab, "Team/People"));
        ASSERT_EQ(seq.size(), 1U);
        EXPECT_EQ(xmp_container_kind(store.entry(seq.front())), Kind::Seq);
        XmpPortableOptions dump;
        dump.include_existing_xmp = true;
        dump.existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        dump.preferred_prefixes = { { "urn:lab", "company" },
                                    { "urn:staff", "people" } };
        const auto measure      = dump_xmp_portable(store, {}, dump);
        ASSERT_EQ(measure.status, XmpDumpStatus::OutputTruncated);
        Bytes bytes(static_cast<size_t>(measure.needed));
        ASSERT_EQ(dump_xmp_portable(store, bytes, dump).status,
                  XmpDumpStatus::Ok);
        const auto xml = bytes_view(bytes);
        EXPECT_NE(xml.find("<company:People>"), View::npos);
        EXPECT_NE(xml.find("<people:Name>  Lee &amp; Co  </people:Name>"),
                  View::npos);
        EXPECT_LT(xml.find("Lee &amp;"), xml.find(">Kim<"));
        EXPECT_LT(xml.find(">Evening<"), xml.find(">Sera<"));
        EXPECT_EQ(xml.find("urn:unused"), View::npos);
#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
        MetaStore decoded;
        XmpDecodeOptions decode;
        decode.preserve_custom_structures = true;
        ASSERT_EQ(
            decode_xmp_packet(bytes, decoded, EntryFlags::None, decode).status,
            XmpDecodeStatus::Ok);
        decoded.finalize();
        EXPECT_EQ(text(decoded, kLab, "Team/People[1]/?rdf:type"), "Lead");
        EXPECT_EQ(text(decoded, kLab, "Team/People[1]/Roles[2]"), "Host");
        EXPECT_EQ(text(decoded, kLab,
                       "Team/People[2]/nsu_75726e3a7374616666:Name"),
                  "Kim");
        EXPECT_EQ(text(decoded, kLab, "Team/Title[@xml:lang=it]"), "Sera");
#endif
    }

    TEST(NamedXmp, PreservesLocalizedAccessibilityTextAndFixedWidthCodes)
    {
        constexpr View core = "http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/";
        constexpr Field fields[] = {
            { "XMP-iptcCore:AltTextAccessibility-fr", "Un visage" },
            { "XMP-iptcCore:AltTextAccessibility", "A face" },
            { "XMP-iptcCore:ExtDescrAccessibility-fr", "De face" },
            { "XMP-iptcCore:Scene", "010100" },
            { "XMP-iptcCore:Scene", "010200" },
            { "XMP-iptcCore:SubjectCode", "01002003" },
            { "XMP-iptcCore:SubjectCode", "01000000" },
        };
        MetaStore store;
        ASSERT_TRUE(create_named_metadata(fields, &store).ok());
        EXPECT_EQ(text(store, core, "AltTextAccessibility[@xml:lang=x-default]"),
                  "A face");
        EXPECT_EQ(text(store, core, "AltTextAccessibility[@xml:lang=fr]"),
                  "Un visage");
        EXPECT_EQ(text(store, core, "ExtDescrAccessibility[@xml:lang=fr]"),
                  "De face");
        EXPECT_EQ(text(store, core, "Scene[1]"), "010100");
        EXPECT_EQ(text(store, core, "Scene[2]"), "010200");
        EXPECT_EQ(text(store, core, "SubjectCode[1]"), "01002003");
        EXPECT_EQ(text(store, core, "SubjectCode[2]"), "01000000");
        for (const auto& bad : {
                 Field { "XMP-iptcCore:Scene", "10100" },
                 Field { "XMP-iptcCore:Scene", "0101000" },
                 Field { "XMP-iptcCore:Scene", "0101a0" },
                 Field { "XMP-iptcCore:SubjectCode", "0100203" },
                 Field { "XMP-iptcCore:SubjectCode", "IPTC:01002003" },
                 Field { "XMP-iptcCore:SubjectCode", "01 02003" },
             }) {
            const Field mixed[] = { { "IFD0:Artist", "withheld" }, bad };
            expect_unchanged(mixed, {}, Status::InvalidValue, 1U);
        }
    }

    TEST(NamedXmp, ValidatesUnusedDeclarationsAndReservesStandardNames)
    {
        constexpr Field ordinary[] = { { "IFD0:Artist", "A" } };
        constexpr auto no_field    = kInvalidMetadataCreationFieldIndex;
        MetadataNamedOptions options;
        for (const auto& pair : std::array {
                 XmpNamespacePrefix { "urn:lab", "second" },
                 XmpNamespacePrefix { "urn:two", "LAB" },
                 XmpNamespacePrefix { "urn:two", "Dc" },
                 XmpNamespacePrefix { "urn:two", "IptcExt" },
                 XmpNamespacePrefix { "urn:two", "nsu_6162" },
                 XmpNamespacePrefix { "urn:two", "xmlThing" },
                 XmpNamespacePrefix { "urn:two", "bad:name" },
                 XmpNamespacePrefix { "urn:space bad", "ok" },
                 XmpNamespacePrefix { std::string(kDc), "other" },
                 XmpNamespacePrefix {
                     "http://www.metadataworkinggroup.com/schemas/regions/",
                     "other" },
             }) {
            SCOPED_TRACE(pair.prefix);
            const XmpNamespacePrefix groups[] = { { "urn:lab", "lab" }, pair };
            options.xmp_namespaces            = groups;
            expect_unchanged(ordinary, options, Status::InvalidOptions,
                             no_field);
        }
        const XmpNamespacePrefix lab[] = { { "urn:lab", "lab" } };
        options.xmp_namespaces         = lab;
        for (const View invalid :
             { "XMP-missing:Job", "XMP-lab:", "XMP-lab:Job/",
               "XMP-lab:Job[]/Name", "XMP-lab:Job/xml:lang",
               "XMP-lab:Job/?rdf:type", "XMP-lab:Job/nsu_6162:Name",
               "XMP-lab:Job/missing:Name", "XMP-lab:Job/Crew[1]/Name",
               "XMP-lab:A/B/C/D/E/F/G/H/I" }) {
            SCOPED_TRACE(invalid);
            const Shape bad[]  = { { invalid } };
            options.xmp_fields = bad;
            expect_unchanged(ordinary, options, Status::InvalidOptions,
                             no_field);
        }
        constexpr Shape clash[] = { { "XMP-lab:Job", Kind::LangAlt },
                                    { "XMP-lab:Job-en" } };
        options.xmp_fields      = clash;
        expect_unchanged(ordinary, options, Status::InvalidOptions, no_field);
        constexpr Shape inconsistent[] = { { "XMP-lab:Job", Kind::Seq },
                                           { "XMP-lab:Job/Title" } };
        options.xmp_fields             = inconsistent;
        expect_unchanged(ordinary, options, Status::InvalidOptions, no_field);
        constexpr Shape duplicate[] = { { "XMP-lab:Job" }, { "XMP-lab:Job" } };
        options.xmp_fields          = duplicate;
        expect_unchanged(ordinary, options, Status::InvalidOptions, no_field);
        std::vector<Shape> too_many(kMetadataCreationMaxFields + 1U);
        options.xmp_fields = too_many;
        expect_unchanged(ordinary, options, Status::LimitExceeded, no_field);
    }

    TEST(NamedXmp, BudgetsIncludeSchemaAndNamesStayLocalToEachCall)
    {
        const XmpNamespacePrefix groups[] = { { "urn:lab", "lab" } };
        constexpr Shape schema[]          = { { "XMP-lab:Code" } };
        constexpr Field field[]           = { { "XMP-lab:Code", "ABC" } };
        MetadataNamedOptions options;
        options.xmp_namespaces = groups;
        options.xmp_fields     = schema;
        options.max_fields     = 1U;
        options.max_text_bytes = groups[0].uri.size() + groups[0].prefix.size()
                                 + schema[0].name.size() + field[0].name.size()
                                 + field[0].value.size();
        MetaStore store;
        ASSERT_TRUE(create_named_metadata(field, &store, options).ok());
        EXPECT_EQ(text(store, kLab, "Code"), "ABC");
        --options.max_text_bytes;
        expect_unchanged(field, options, Status::LimitExceeded, 0U);
        expect_unchanged(field, {}, Status::UnknownName, 0U);
        const XmpNamespacePrefix other[] = { { "urn:xyz", "lab" } };
        options.xmp_namespaces           = other;
        ++options.max_text_bytes;
        ASSERT_TRUE(create_named_metadata(field, &store, options).ok());
        EXPECT_EQ(text(store, "urn:xyz", "Code"), "ABC");
        EXPECT_TRUE(text(store, kLab, "Code").empty());
    }

    TEST(NamedXmp, RejectsSparseRecordsBadSelectorsAndMixedAssignments)
    {
        const XmpNamespacePrefix namespaces[] = { { "urn:lab", "lab" } };
        constexpr Shape schema[]              = {
            { "XMP-lab:People", Kind::Seq },
            { "XMP-lab:People[]/Name", Kind::LangAlt },
            { "XMP-lab:People[]/Crew", Kind::Bag },
            { "XMP-lab:People[]/Crew[]/Id" },
        };
        MetadataNamedOptions options;
        options.xmp_namespaces = namespaces;
        options.xmp_fields     = schema;
        for (const View name :
             { "XMP-lab:People[0]/Name", "XMP-lab:People[01]/Name",
               "XMP-lab:People[2]/Name", "XMP-lab:People[1]/Name-bad_lang",
               "XMP-lab:People[1]/Crew[2]/Id", "XMP-lab:People",
               "XMP-lab:People[]/Name" }) {
            SCOPED_TRACE(name);
            const Field mixed[] = { { "ExifIFD:ISO", "400" },
                                    { "IPTC:City", "Paris" },
                                    { name, "one" } };
            expect_unchanged(mixed, options, Status::InvalidValue, 2U);
        }
        constexpr Field overflow[]
            = { { "XMP-lab:People[4294967296]/Name", "A" } };
        expect_unchanged(overflow, options, Status::OutOfRange, 0U);
        constexpr Field duplicate[]
            = { { "XMP-lab:People[1]/Name-en-US", "Name" },
                { "XMP-lab:People[1]/Name-EN-us", "Other" } };
        expect_unchanged(duplicate, options, Status::Duplicate, 1U);
        constexpr Field groups[] = { { "XMP-lab:People[1]/Crew[1]/Id", "one" },
                                     { "XMP-lab:People[2]/Crew[2]/Id", "two" } };
        expect_unchanged(groups, options, Status::InvalidValue, 1U);
        constexpr Field two_origins[]
            = { { "XMP-iptcExt:LocationCreated[1]/City", "Paris" },
                { "XMP-iptcExt:LocationCreated[2]/City", "Nice" } };
        expect_unchanged(two_origins, {}, Status::OutOfRange, 1U);
        constexpr Field bad_country[]
            = { { "XMP-iptcExt:LocationShown[1]/CountryCode", "F1" } };
        expect_unchanged(bad_country, {}, Status::InvalidValue, 0U);
        constexpr Field bad_identifier[]
            = { { "XMP-iptcExt:LocationCreated[1]/LocationId", "no scheme" } };
        expect_unchanged(bad_identifier, {}, Status::InvalidValue, 0U);
        constexpr Field alias[]
            = { { "XMP-iptcCore:CreatorCity", "Paris" },
                { "XMP-iptcCore:CreatorContactInfo/CiAdrCity", "Nice" } };
        expect_unchanged(alias, {}, Status::Duplicate, 1U);
    }

    constexpr std::array kBox {
        Field { "XMP-iptcExt:ImageRegion[1]/RegionBoundary/rbShape",
                "rectangle" },
        Field { "XMP-iptcExt:ImageRegion[1]/RegionBoundary/rbUnit", "relative" },
        Field { "XMP-iptcExt:ImageRegion[1]/RegionBoundary/rbX",
                "0.1234567890123456789" },
        Field { "XMP-iptcExt:ImageRegion[1]/RegionBoundary/rbY", "0" },
        Field { "XMP-iptcExt:ImageRegion[1]/RegionBoundary/rbW",
                "0.8765432109876543211" },
        Field { "XMP-iptcExt:ImageRegion[1]/RegionBoundary/rbH", "1" },
    };

    constexpr std::array kFace {
        Field { "XMP-mwg-rs:Regions/AppliedToDimensions/stDim:w", "3" },
        Field { "XMP-mwg-rs:Regions/AppliedToDimensions/stDim:h", "2" },
        Field { "XMP-mwg-rs:Regions/AppliedToDimensions/stDim:unit", "pixel" },
        Field { "XMP-mwg-rs:Regions/RegionList[1]/Name", "portrait-name" },
        Field { "XMP-mwg-rs:Regions/RegionList[1]/Area/stArea:unit",
                "normalized" },
        Field { "XMP-mwg-rs:Regions/RegionList[1]/Area/stArea:x", "0.25" },
        Field { "XMP-mwg-rs:Regions/RegionList[1]/Area/stArea:y", "0.5" },
        Field { "XMP-mwg-rs:Regions/RegionList[1]/Area/stArea:w", "0.5" },
        Field { "XMP-mwg-rs:Regions/RegionList[1]/Area/stArea:h", "1" },
    };

    TEST(NamedXmp, ValidatesExactEdgesExclusiveShapesAndUniqueIds)
    {
        MetaStore store;
        ASSERT_TRUE(create_named_metadata(kBox, &store).ok());
        EXPECT_EQ(text(store, kExt, "ImageRegion[1]/RegionBoundary/rbW"),
                  "0.8765432109876543211");
        auto box     = kBox;
        box[4].value = "0.8765432109876543212";
        expect_unchanged(box, {}, Status::OutOfRange, 4U);
        box[4].value = "0";
        expect_unchanged(box, {}, Status::OutOfRange, 4U);
        box[4].value = "1/3";
        expect_unchanged(box, {}, Status::InvalidValue, 4U);
        box[4].value = "1e-20";
        expect_unchanged(box, {}, Status::OutOfRange, 4U);
        box          = kBox;
        box[0].value = "circle";
        expect_unchanged(box, {}, Status::Conflict, 4U);
        box[0].value = "ellipse";
        expect_unchanged(box, {}, Status::InvalidValue, 0U);
        box          = kBox;
        box[1].value = "pixels";
        expect_unchanged(box, {}, Status::InvalidValue, 1U);
        box[1].value = "pixel";
        box[2].value = "4294967295";
        expect_unchanged(box, {}, Status::OutOfRange, 4U);

        constexpr Field polygon[] = {
            { "XMP-iptcExt:ImageRegion[1]/RegionBoundary/rbShape", "polygon" },
            { "XMP-iptcExt:ImageRegion[1]/RegionBoundary/rbUnit", "relative" },
            { "XMP-iptcExt:ImageRegion[1]/RegionBoundary/rbVertices[1]/rbX",
              "0.25" },
            { "XMP-iptcExt:ImageRegion[1]/RegionBoundary/rbVertices[1]/rbY",
              "0.5" },
        };
        expect_unchanged(std::span(polygon).first(3U), {}, Status::InvalidValue,
                         2U);
        ASSERT_TRUE(create_named_metadata(polygon, &store).ok());
        constexpr Field reused[]
            = { { "XMP-iptcExt:ImageRegion[2]/rId", "same" },
                { "XMP-iptcExt:ImageRegion[1]/rId", "same" } };
        expect_unchanged(reused, {}, Status::Duplicate, 1U);
        ASSERT_TRUE(create_named_metadata(kFace, &store).ok());
        auto face     = kFace;
        face[7].value = "0.5000000000000000001";
        expect_unchanged(face, {}, Status::OutOfRange, 7U);
        face          = kFace;
        face[1].value = "2.1";
        expect_unchanged(face, {}, Status::OutOfRange, 1U);
        face          = kFace;
        face[4].value = "pixel";
        expect_unchanged(face, {}, Status::InvalidValue, 4U);
        expect_unchanged(std::span(kFace).subspan(3U), {}, Status::InvalidValue,
                         0U);
    }

    TEST(NamedXmp, KeepsRegionsOnSameImageAndOmitsThemOnTransfer)
    {
        std::vector<Field> fields(kFace.begin(), kFace.end());
        fields.insert(fields.end(), kBox.begin(), kBox.end());
        fields.push_back({ "XMP-iptcExt:ImageRegion[1]/Name", "region-name" });
        fields.push_back({ "XMP-dc:Title", "keep-title" });
        MetaStore store;
        ASSERT_TRUE(create_named_metadata(fields, &store).ok());
        PrepareTransferRequest request;
        request.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        request.target_image_spec.has_dimensions = true;
        request.target_image_spec.width          = 3U;
        request.target_image_spec.height         = 2U;
        PreparedTransferBundle bundle;
        for (bool same_image : { false, true }) {
            for (bool personal_filter : { false, true }) {
                request.xmp_image_data_unchanged = same_image;
                request.omit_personal            = personal_filter;
                const auto prepared
                    = prepare_metadata_for_target(store, request, &bundle);
                ASSERT_EQ(prepared.status, TransferStatus::Ok)
                    << prepared.message;
                const auto xml = bytes_view(bundle.generated_xmp_sidecar);
                EXPECT_NE(xml.find("keep-title"), View::npos);
                for (const View word : { "RegionList", "ImageRegion",
                                         "portrait-name", "region-name" })
                    EXPECT_EQ(xml.find(word) != View::npos,
                              same_image && !personal_filter)
                        << word;
            }
        }
    }

#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
    static void add_3x2_frame(container_test::JpegFixture& fixture)
    {
        const unsigned char sof[] = { 0xff, 0xc0, 0, 11, 8,    0, 2,
                                      0,    3,    1, 1,  0x11, 0 };
        const auto frame          = std::as_bytes(std::span(sof));
        fixture.bytes.insert(fixture.bytes.begin()
                                 + static_cast<std::ptrdiff_t>(
                                     fixture.scan_offset),
                             frame.begin(), frame.end());
        fixture.scan_offset += frame.size();
    }

    static Bytes jpeg_with_descriptions(View descriptions)
    {
        const std::string xml
            = "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'"
              " xmlns:tiff='http://ns.adobe.com/tiff/1.0/'"
              " xmlns:exif='http://ns.adobe.com/exif/1.0/'>"
              + std::string(descriptions) + "</rdf:RDF>";
        constexpr char prefix[] = "http://ns.adobe.com/xap/1.0/";
        const size_t length     = 2U + sizeof(prefix) + xml.size();
        Bytes header            = { std::byte { 0xFF }, std::byte { 0xE1 },
                                    static_cast<std::byte>(length >> 8U),
                                    static_cast<std::byte>(length & 0xFFU) };
        container_test::append_bytes(&header, std::as_bytes(std::span(prefix)));
        container_test::append_bytes(&header, std::as_bytes(std::span(xml)));
        auto fixture = container_test::make_jpeg_fixture();
        add_3x2_frame(fixture);
        fixture.bytes.insert(fixture.bytes.begin() + 2, header.begin(),
                             header.end());
        return std::move(fixture.bytes);
    }

    TEST(NamedXmp, SameJpegPreservesSubjectAndNativeFramePropertyNames)
    {
        constexpr View rdf      = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";
        constexpr View tiff     = "http://ns.adobe.com/tiff/1.0/";
        constexpr View exif     = "http://ns.adobe.com/exif/1.0/";
        constexpr Field title[] = { { "XMP-dc:Title", "keep-title" } };
        for (const bool standard : { false, true }) {
            const auto jpeg = jpeg_with_descriptions(
                standard ? "<rdf:Description rdf:about='urn:image:original'"
                           " tiff:Orientation='6' tiff:ImageLength='2'/>"
                           "<rdf:Description rdf:about='urn:image:original'"
                           " exif:PixelXDimension='3'/>"
                         : "<rdf:Description rdf:about='urn:image:original'"
                           " tiff:Orientation='6' tiff:ImageHeight='2'"
                           " exif:ExifImageWidth='3'/>");
            Bytes edited;
            const auto result = create_missing_metadata(jpeg, title, &edited);
            ASSERT_TRUE(result.ok())
                << metadata_create_only_status_name(result.status);
            const auto read = read_transfer_source_snapshot_bytes(edited);
            ASSERT_EQ(read.status, TransferStatus::Ok);
            const auto& store = read.snapshot.store;
            EXPECT_EQ(text(store, rdf, "About"), "urn:image:original");
            EXPECT_EQ(text(store, tiff, "Orientation"), "6");
            EXPECT_EQ(text(store, tiff,
                           standard ? "ImageLength" : "ImageHeight"),
                      "2");
            EXPECT_EQ(text(store, exif,
                           standard ? "PixelXDimension" : "ExifImageWidth"),
                      "3");

            PrepareTransferRequest request;
            request.xmp_existing_namespace_policy
                = XmpExistingNamespacePolicy::PreserveCustom;
            PreparedTransferBundle bundle;
            ASSERT_EQ(
                prepare_metadata_for_target(store, request, &bundle).status,
                TransferStatus::Ok);
            const auto xml = bytes_view(bundle.generated_xmp_sidecar);
            EXPECT_NE(xml.find("keep-title"), View::npos);
            for (View token :
                 { "urn:image:original", "tiff:Orientation", "tiff:ImageLength",
                   "tiff:ImageHeight", "exif:PixelXDimension",
                   "exif:ExifImageWidth" }) {
                EXPECT_EQ(xml.find(token), View::npos) << token;
            }
        }
        const Bytes sentinel = { std::byte { 0x71 } };
        for (View descriptions :
             { "<rdf:Description rdf:about='urn:one'/>"
               "<rdf:Description rdf:about='urn:two'/>",
               "<rdf:Description tiff:StripOffsets='8'/>" }) {
            Bytes output = sentinel;
            EXPECT_FALSE(
                create_missing_metadata(jpeg_with_descriptions(descriptions),
                                        title, &output)
                    .ok());
            EXPECT_EQ(output, sentinel);
        }
    }

    TEST(NamedXmp, PreservesOccupiedRecordsWithoutSplicingNewMembers)
    {
        const auto blank = container_test::make_jpeg_fixture();
        constexpr Field initial[]
            = { { "XMP-iptcCore:CreatorCity", "Rome" },
                { "XMP-iptcExt:LocationShown[1]/City", "Paris" },
                { "XMP-dc:Title-fr", "Original" } };
        Bytes before;
        ASSERT_TRUE(
            create_missing_metadata(blank.bytes, initial, &before).ok());
        constexpr Field addition[]
            = { { "XMP-iptcCore:CreatorWorkEmail", "other@example.org" },
                { "XMP-iptcExt:LocationShown[1]/CountryCode", "ITA" },
                { "XMP-dc:Title-FR", "Replacement" },
                { "XMP-dc:Title-it", "Nuovo" } };
        Bytes after;
        const auto result = create_missing_metadata(before, addition, &after);
        ASSERT_TRUE(result.ok())
            << metadata_create_only_status_name(result.status);
        EXPECT_EQ(result.created, 1U);
        EXPECT_EQ(result.preserved, 3U);
        EXPECT_EQ(result.rejected, 3U);
        const auto xml = bytes_view(after);
        EXPECT_NE(xml.find("Nuovo"), View::npos);
        EXPECT_NE(xml.find("Original"), View::npos);
        EXPECT_EQ(xml.find("Replacement"), View::npos);
        EXPECT_EQ(xml.find("other@example.org"), View::npos);
        EXPECT_EQ(xml.find("CountryCode"), View::npos);
        MetadataNamedOptions options;
        options.synchronize  = true;
        const Bytes snapshot = after;
        EXPECT_EQ(
            create_missing_metadata(before, addition, &after, options).status,
            MetadataCreateOnlyStatus::IncompatibleMetadata);
        EXPECT_EQ(after, snapshot);
    }

    TEST(NamedXmp, ChecksPixelClaimsBeforeEditsAndPreservesExistingRegions)
    {
        auto fixture         = container_test::make_jpeg_fixture();
        const Bytes sentinel = { std::byte { 0x23 } };
        Bytes output         = sentinel;
        // No frame marker means no verified canvas, even with supplied dimensions.
        EXPECT_EQ(create_missing_metadata(fixture.bytes, kFace, &output).status,
                  MetadataCreateOnlyStatus::IncompatibleMetadata);
        EXPECT_EQ(output, sentinel);
        add_3x2_frame(fixture);
        auto box           = kBox;
        box[1].value       = "pixel";
        box[2].value       = "2.5";
        box[4].value       = "0.5000000000000000001";
        const auto refused = create_missing_metadata(fixture.bytes, box,
                                                     &output);
        EXPECT_EQ(refused.status,
                  MetadataCreateOnlyStatus::IncompatibleMetadata);
        EXPECT_EQ(refused.failed_field, 4U);
        EXPECT_EQ(output, sentinel);

        box[4].value = "0.5";
        std::vector<Field> fields(kFace.begin(), kFace.end());
        fields.insert(fields.end(), box.begin(), box.end());
        const auto edited = create_missing_metadata(fixture.bytes, fields,
                                                    &output);
        ASSERT_TRUE(edited.ok())
            << metadata_create_only_status_name(edited.status);
        constexpr Field unrelated[] = { { "XMP-dc:Title", "Landscape" } };
        Bytes titled;
        const auto next = create_missing_metadata(output, unrelated, &titled);
        ASSERT_TRUE(next.ok()) << metadata_create_only_status_name(next.status);
        EXPECT_NE(bytes_view(titled).find("portrait-name"), View::npos);
        EXPECT_NE(bytes_view(titled).find("ImageRegion"), View::npos);
        Bytes replay;
        const auto repeat = create_missing_metadata(titled, fields, &replay);
        ASSERT_TRUE(repeat.ok());
        EXPECT_EQ(repeat.created, 0U);
        EXPECT_EQ(repeat.rejected, 0U);
        EXPECT_EQ(replay, titled);
    }
#endif

}  // namespace
}  // namespace openmeta
