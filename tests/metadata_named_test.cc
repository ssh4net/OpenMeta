// SPDX-License-Identifier: Apache-2.0
#include "openmeta/metadata_named.h"

#include "openmeta/exif_tiff_serialize.h"
#include "openmeta/iptc_iim_serialize.h"
#include "openmeta/xmp_dump.h"

#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <string>
#include <vector>

namespace openmeta {
namespace {

    using Field  = MetadataAssignment;
    using Status = MetadataNamedStatus;

    static std::string_view text(const MetaStore& store, const MetaKeyView& key)
    {
        const auto ids = store.find_all(key);
        if (ids.size() != 1U)
            return {};
        const auto& value = store.entry(ids.front()).value;
        if (value.kind != MetaValueKind::Text)
            return {};
        const auto bytes = store.arena().span(value.data.span);
        return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
    }

    static constexpr std::string_view kDc = "http://purl.org/dc/elements/1.1/";

    TEST(NamedMetadata, WritesBothIimPairsAndNativeContactWithoutGuessingXmp)
    {
        const Field fields[] = {
            { "IPTC:TimeCreated", "15:00:01-00:00" },
            { "IPTC:DigitalCreationTime", "230102+0930" },
            { "IPTC:DateCreated", "2024:02:29" },
            { "IPTC:DigitalCreationDate", "2025-01-02" },
            { "IPTC:OriginatingProgram", "Editor 2" },
            { "IPTC:ProgramVersion", "1.0" },
            { "IPTC:Contact", "Desk A" },
            { "IPTC:Contact", "Büro B" },
        };
        MetaStore store;
        const auto created
            = make_xmp_property_key_view("http://ns.adobe.com/photoshop/1.0/",
                                         "DateCreated");
        const auto digital
            = make_xmp_property_key_view("http://ns.adobe.com/xap/1.0/",
                                         "CreateDate");
        ASSERT_TRUE(create_named_metadata(fields, &store).ok());
        EXPECT_TRUE(store.find_all(created).empty());
        EXPECT_TRUE(store.find_all(digital).empty());
        EXPECT_EQ(text(store, make_iptc_dataset_key_view(2U, 55U)), "20240229");
        EXPECT_EQ(text(store, make_iptc_dataset_key_view(2U, 60U)),
                  "150001-0000");
        EXPECT_EQ(text(store, make_iptc_dataset_key_view(2U, 62U)), "20250102");
        EXPECT_EQ(text(store, make_iptc_dataset_key_view(2U, 63U)),
                  "230102+0930");
        EXPECT_EQ(text(store, make_iptc_dataset_key_view(2U, 65U)), "Editor 2");
        EXPECT_EQ(text(store, make_iptc_dataset_key_view(2U, 70U)), "1.0");
        EXPECT_EQ(store.find_all(make_iptc_dataset_key_view(1U, 90U)).size(),
                  1U);
        EXPECT_EQ(store.find_all(make_iptc_dataset_key_view(2U, 118U)).size(),
                  2U);

        MetadataNamedOptions options;
        options.synchronize = true;
        const auto result   = create_named_metadata(fields, &store, options);
        ASSERT_TRUE(result.ok()) << metadata_named_status_name(result.status)
                                 << " at " << result.failed_field;
        EXPECT_EQ(text(store, created), "2024-02-29T15:00:01-00:00");
        EXPECT_EQ(text(store, digital), "2025-01-02T23:01:02+09:30");
        EXPECT_EQ(text(store, make_exif_tag_key_view("exififd", 0x9004U)),
                  "2025:01:02 23:01:02");
        EXPECT_TRUE(store
                        .find_all(make_xmp_property_key_view(
                            "http://ns.adobe.com/xap/1.0/", "CreatorTool"))
                        .empty());
        EXPECT_TRUE(
            store.find_all(make_xmp_property_key_view(kDc, "creator[1]"))
                .empty());

        const Field conflict[]
            = { fields[0],
                fields[2],
                { "XMP-photoshop:DateCreated", "2024-03-01T12:30:00Z" } };
        const auto failed = create_named_metadata(conflict, &store, options);
        EXPECT_EQ(failed.status, Status::Conflict);
        EXPECT_EQ(failed.failed_field, 2U);
        EXPECT_EQ(text(store, created), "2024-02-29T15:00:01-00:00");

        options.preferred     = true;
        const Field reverse[] = { { "DateCreated", "2023-09" } };
        ASSERT_TRUE(create_named_metadata(reverse, &store, options).ok());
        EXPECT_EQ(text(store, created), "2023-09");
        const auto ids = store.find_all(make_iptc_dataset_key_view(2U, 55U));
        ASSERT_EQ(ids.size(), 1U);
        const auto& value = store.entry(ids.front()).value;
        ASSERT_EQ(value.kind, MetaValueKind::Bytes);
        const auto payload = store.arena().span(value.data.span);
        ASSERT_EQ(payload.size(), 8U);
        EXPECT_EQ(std::memcmp(payload.data(), "20230900", 8U), 0);
        EXPECT_TRUE(
            store.find_all(make_iptc_dataset_key_view(2U, 60U)).empty());
        EXPECT_TRUE(store.find_all(digital).empty());
        const Field fraction[]
            = { { "DateCreated", "2023-09-19T15:00:01.35Z" } };
        EXPECT_EQ(create_named_metadata(fraction, &store, options).status,
                  Status::Unsupported);
        EXPECT_EQ(text(store, created), "2023-09");
    }

    TEST(NamedMetadata, ValidatesIimPrecisionCompanionsAndEncodedByteLimits)
    {
        MetaStore store;
        const Field dates[] = { { "IPTC:DateCreated", "2022" },
                                { "IPTC:DigitalCreationDate", "20241000" } };
        ASSERT_TRUE(create_named_metadata(dates, &store).ok());
        EXPECT_EQ(text(store, make_iptc_dataset_key_view(2U, 55U)), "20220000");
        EXPECT_EQ(text(store, make_iptc_dataset_key_view(2U, 62U)), "20241000");
        for (const auto& bad : {
                 Field { "IPTC:DateCreated", "1900-02-29" },
                 Field { "IPTC:DateCreated", "2023-01:29" },
                 Field { "IPTC:DateCreated", "00000000" },
                 Field { "IPTC:DigitalCreationDate", "20240031" },
                 Field { "IPTC:TimeCreated", "00:00:00" },
                 Field { "IPTC:DigitalCreationTime", "123456Z" },
             }) {
            const Field values[] = { { "IPTC:Contact", "Changed" }, bad };
            const auto error     = create_named_metadata(values, &store);
            EXPECT_EQ(error.status, Status::InvalidValue) << bad.value;
            EXPECT_EQ(error.failed_field, 1U);
        }
        for (const auto& invalid :
             { "24:00:00", "12:60:00", "115961", "14:15", "23:12:00+24:00",
               "000001-1260", "13:00:45.0" }) {
            const Field values[] = { { "IPTC:DateCreated", "2024-02-29" },
                                     { "IPTC:TimeCreated", invalid } };
            EXPECT_EQ(create_named_metadata(values, &store).status,
                      Status::InvalidValue)
                << invalid;
        }
        const Field partial[] = { dates[0], { "IPTC:TimeCreated", "010203" } };
        EXPECT_EQ(create_named_metadata(partial, &store).status,
                  Status::InvalidValue);
        EXPECT_EQ(text(store, make_iptc_dataset_key_view(2U, 55U)), "20220000");

        struct Limit {
            std::string_view name;
            size_t bytes;
        };
        for (const Limit& limit : { Limit { "IPTC:OriginatingProgram", 32U },
                                    Limit { "IPTC:ProgramVersion", 10U },
                                    Limit { "IPTC:Contact", 128U } }) {
            const std::string exact  = std::string(limit.bytes - 2U, 'a') + "é";
            const std::string excess = exact + 'a';
            const Field valid[]      = { { limit.name, exact } };
            const Field invalid[]    = { { limit.name, excess } };
            ASSERT_TRUE(create_named_metadata(valid, &store).ok());
            EXPECT_EQ(create_named_metadata(invalid, &store).status,
                      Status::LimitExceeded);
        }
    }

    TEST(NamedMetadata, ValidatesExtensionNumbersAndClosedPlusTerms)
    {
        constexpr std::string_view ns
            = "http://iptc.org/std/Iptc4xmpExt/2008-02-29/";
        const Field fields[] = {
            { "Event-de", "Eröffnung" },
            { "Event", "Opening" },
            { "XMP-plus:CopyrightStatus",
              "http://ns.useplus.org/ldf/vocab/CS-PRO" },
            { "ModelAge", "0" },
            { "ModelAge", "22" },
            { "MaxAvailWidth", "2000" },
            { "DigImageGUID", "urn:item:7" },
            { "ModelReleaseStatus", "http://ns.useplus.org/ldf/vocab/MR-UMR" },
            { "MinorModelAgeDisclosure",
              "http://ns.useplus.org/ldf/vocab/AG-A25" },
        };
        MetadataNamedOptions opts;
        opts.preferred = true;
        MetaStore store;
        auto made = create_named_metadata(fields, &store, opts);
        ASSERT_TRUE(made.ok()) << made.failed_field;
        EXPECT_EQ(text(store,
                       make_xmp_property_key_view(ns, "Event[@xml:lang=de]")),
                  "Eröffnung");
        EXPECT_EQ(text(store, make_xmp_property_key_view(ns, "ModelAge[1]")),
                  "0");
        EXPECT_EQ(text(store, make_xmp_property_key_view(ns, "ModelAge[2]")),
                  "22");
        EXPECT_EQ(text(store, make_xmp_property_key_view(ns, "DigImageGUID")),
                  "urn:item:7");
        const Field bad[] = {
            { "CopyrightStatus", "CS-PRO" },
            { "CopyrightStatus", "http://ns.useplus.org/ldf/vocab/MR-UMR" },
            { "ModelAge", "-1" },
            { "ModelAge", "12.5" },
            { "MaxAvailHeight", "0" },
            { "MaxAvailWidth", "4294967296" },
            { "DigitalSourceType", "not a URI" },
            { "ModelReleaseStatus", "http://ns.useplus.org/ldf/vocab/PR-UPR" },
            { "PropertyReleaseStatus", "http://ns.useplus.org/ldf/vocab/PR-X" },
            { "DataMining", "https://example.org/DMI-PROHIBITED" },
            { "MinorModelAgeDisclosure",
              "http://ns.useplus.org/ldf/vocab/AG-A14" },
            { "MinorModelAgeDisclosure",
              "http://ns.useplus.org/ldf/vocab/AG-A26" },
        };
        for (const auto& last : bad) {
            const Field broken[] = { { "Event", "Changed" }, last };
            const auto failure   = create_named_metadata(broken, &store, opts);
            EXPECT_FALSE(failure.ok()) << last.name;
            EXPECT_EQ(failure.failed_field, 1U);
            EXPECT_EQ(text(store, make_xmp_property_key_view(
                                      ns, "Event[@xml:lang=x-default]")),
                      "Opening");
        }
    }

    TEST(NamedMetadata, NativeTextUsesExactKeysAndKeepsOrder)
    {
        const Field fields[] = {
            { "JPEG:Comment", "first" },
            { "File:Comment", "café" },
            { "PNG:CreationTime", "2026-12-31T03:00:00Z" },
            { "PNG:Title", "Light" },
            { "png:title-fr-CA", "Lumière" },
            { "PNG:Collection", "Travel" },
            { "PNG:Collection", "Nature" },
        };
        MetaStore store;
        const auto result = create_named_metadata(fields, &store);
        ASSERT_TRUE(result.ok()) << result.failed_field;
        EXPECT_EQ(result.entries_created, 8U);
        const auto comments = store.find_all(make_comment_key_view());
        ASSERT_EQ(comments.size(), 2U);
        EXPECT_EQ(comments.front(), 0U);
        EXPECT_EQ(comments.back(), 1U);
        EXPECT_EQ(text(store, make_png_text_key_view("Creation Time", "text")),
                  fields[2].value);
        EXPECT_EQ(text(store, make_png_text_key_view("Title", "language")),
                  "fr-CA");
        EXPECT_EQ(store.find_all(make_png_text_key_view("Title", "text")).size(),
                  2U);
        EXPECT_EQ(
            store.find_all(make_png_text_key_view("Collection", "text")).size(),
            2U);
        EXPECT_TRUE(
            store.find_all(make_png_text_key_view("title", "text")).empty());
        const Field duplicate[] = { fields[4], { "PNG:Title-FR-ca", "Other" } };
        const auto failed       = create_named_metadata(duplicate, &store);
        EXPECT_EQ(failed.status, Status::Duplicate);
        EXPECT_EQ(failed.failed_field, 1U);
        const Field invalid[] = { { "PNG:Title-en--US", "bad" } };
        EXPECT_EQ(create_named_metadata(invalid, &store).status,
                  Status::InvalidValue);
        MetadataNamedOptions preferred;
        preferred.preferred      = true;
        const Field short_name[] = { { "Comment", "ambiguous" } };
        EXPECT_EQ(create_named_metadata(short_name, &store, preferred).status,
                  Status::UnknownName);
        EXPECT_EQ(store.entries().size(), 8U);
    }

    TEST(NamedMetadata, NativeTextHonorsByteLimitsAndCompanionBudget)
    {
        MetaStore store;
        const std::string full(kMetadataJpegCommentMaxBytes, 'A');
        const Field maximum[] = { { "JPEG:Comment", full } };
        ASSERT_TRUE(create_named_metadata(maximum, &store).ok());
        const std::string over  = full + "a";
        const Field oversized[] = { { "JPEG:Comment", over } };
        EXPECT_EQ(create_named_metadata(oversized, &store).status,
                  Status::LimitExceeded);
        EXPECT_EQ(text(store, make_comment_key_view()), full);

        const std::vector<Field> many(kMetadataCreationMaxFields,
                                      { "PNG:Collection-ja", "光" });
        const auto made = create_named_metadata(many, &store);
        ASSERT_TRUE(made.ok());
        EXPECT_EQ(made.entries_created, 2U * many.size());
        for (size_t i = 0U; i < many.size(); ++i) {
            EXPECT_EQ(store.entries()[2U * i].value.text_encoding,
                      TextEncoding::Ascii);
            EXPECT_EQ(store.entries()[2U * i + 1U].value.text_encoding,
                      TextEncoding::Utf8);
        }
    }

    TEST(NamedMetadata, TypedNativeTextValidatesKeysEncodingAndOwnership)
    {
        std::string keyword  = "Custom field";
        std::string original = "UTF-8 value";
        const auto value = make_value_view_text(original, TextEncoding::Utf8);
        const MetadataAuthoringEntry fields[] = {
            { make_comment_key_view(), value },
            { make_png_text_key_view(keyword, "text"), value },
        };
        MetaStore store;
        ASSERT_TRUE(create_metadata_store(fields, &store).ok());
        keyword[0]  = 'x';
        original[0] = 'x';
        EXPECT_EQ(text(store, make_comment_key_view()), "UTF-8 value");
        EXPECT_EQ(text(store, make_png_text_key_view("Custom field", "text")),
                  "UTF-8 value");
        for (const auto* name : { "", " leading", "trailing ", "two  spaces",
                                  "line\nfeed", "\xA0" }) {
            const MetadataAuthoringEntry bad[]
                = { { make_png_text_key_view(name, "text"), value } };
            EXPECT_EQ(create_metadata_store(bad, &store).status,
                      MetadataAuthoringStatus::InvalidKey);
        }
        const MetadataAuthoringEntry bad_text[] = {
            { make_png_text_key_view("Title", "text"),
              make_value_view_text("é", TextEncoding::Ascii) },
        };
        EXPECT_EQ(create_metadata_store(bad_text, &store).status,
                  MetadataAuthoringStatus::InvalidValue);
        EXPECT_EQ(store.entries().size(), 2U);
    }

    TEST(NamedMetadata, DiscoveryAndTypedValues)
    {
        const auto tags = metadata_creation_tags();
        ASSERT_FALSE(tags.empty());
        bool alias = false;
        for (size_t i = 0; i < tags.size(); ++i) {
            const auto& item = tags[i];
            EXPECT_FALSE(item.type.empty());
            EXPECT_NE(item.name.find(':'), std::string_view::npos);
            for (size_t j = 0; j < i; ++j) {
                EXPECT_NE(tags[j].name, item.name);
                EXPECT_NE(tags[j].alias, item.name);
                if (!item.alias.empty()) {
                    EXPECT_NE(tags[j].name, item.alias);
                    EXPECT_NE(tags[j].alias, item.alias);
                }
            }
            if (item.name == "ExifIFD:BodySerialNumber")
                alias = item.alias == "ExifIFD:SerialNumber";
        }
        EXPECT_TRUE(alias);
        const Field values[] = {
            { "ExifIFD:SerialNumber", "B001" },
            { "ExifIFD:ExposureCompensation", "-1/3" },
            { "ExifIFD:FNumber", "2.8" },
            { "ExifIFD:WhiteBalance", "Manual" },
            { "ExifIFD:MeteringMode#", "3" },
            { "ExifIFD:ExposureProgram", "Aperture-priority AE" },
            { "EXIF:ISO#", "320" },
            { "ExifIFD:FocalLengthIn35mmFormat", "75" },
            { "ExifIFD:ExposureTime", "0.008" },
        };
        MetaStore store;
        const auto made = create_named_metadata(values, &store);
        ASSERT_TRUE(made.ok()) << made.failed_field;
        ASSERT_EQ(made.entries_created, std::size(values));
        EXPECT_EQ(text(store, make_exif_tag_key_view("exififd", 0xa431)),
                  "B001");
        EXPECT_EQ(store.entry(1).value.data.sr.numer, -1);
        EXPECT_EQ(store.entry(1).value.data.sr.denom, 3);
        EXPECT_EQ(store.entry(2).value.data.ur.numer, 14U);
        EXPECT_EQ(store.entry(2).value.data.ur.denom, 5U);
        EXPECT_EQ(store.entry(3).value.data.u64, 1U);
        EXPECT_EQ(store.entry(4).value.data.u64, 3U);
        EXPECT_EQ(store.entry(5).value.data.u64, 3U);
        EXPECT_EQ(store.entry(6).value.data.u64, 320U);
        EXPECT_EQ(store.entry(7).value.data.u64, 75U);
        EXPECT_EQ(store.entry(8).value.data.ur.numer, 1U);
        EXPECT_EQ(store.entry(8).value.data.ur.denom, 125U);
        EXPECT_EQ(serialize_exif_tiff(store, {}).status,
                  ExifTiffSerializeStatus::OutputTruncated);
    }

    TEST(NamedMetadata, PreferredPlacementListsAndLanguage)
    {
        const Field values[] = { { "Artist", "Example" },
                                 { "Headline", "Test" },
                                 { "Title", "Light" },
                                 { "XMP-dc:Title-fr", "Lumiere" },
                                 { "IPTC:Keywords", "sky" },
                                 { "IPTC:Keywords", "night" },
                                 { "XMP-dc:Creator", "A" },
                                 { "XMP-dc:Creator", "B" },
                                 { "XMP-photoshop:Headline", "Explicit" },
                                 { "XMP-dc:Subject", "one, two" },
                                 { "IPTC:Credit", "caf\xc3\xa9" } };
        MetaStore store;
        EXPECT_EQ(create_named_metadata(values, &store).status,
                  Status::UnknownName);
        MetadataNamedOptions options;
        options.preferred = true;
        const auto result = create_named_metadata(values, &store, options);
        ASSERT_TRUE(result.ok()) << result.failed_field;
        EXPECT_EQ(text(store, make_exif_tag_key_view("ifd0", 0x13b)),
                  "Example");
        EXPECT_EQ(text(store, make_iptc_dataset_key_view(2, 105)), "Test");
        EXPECT_EQ(text(store, make_xmp_property_key_view(
                                  kDc, "title[@xml:lang=x-default]")),
                  "Light");
        EXPECT_EQ(text(store,
                       make_xmp_property_key_view(kDc, "title[@xml:lang=fr]")),
                  "Lumiere");
        EXPECT_EQ(text(store, make_xmp_property_key_view(kDc, "creator[1]")),
                  "A");
        EXPECT_EQ(text(store, make_xmp_property_key_view(kDc, "creator[2]")),
                  "B");
        EXPECT_EQ(text(store, make_xmp_property_key_view(kDc, "subject[1]")),
                  "one, two");
        EXPECT_EQ(store.find_all(make_iptc_dataset_key_view(2, 25)).size(), 2U);
        EXPECT_EQ(store.find_all(make_iptc_dataset_key_view(1, 90)).size(), 1U);
        EXPECT_EQ(serialize_iptc_iim(store, {}).status,
                  IptcIimSerializeStatus::OutputTruncated);
        XmpPortableOptions xmp;
        xmp.include_exif         = false;
        xmp.include_iptc         = false;
        xmp.include_existing_xmp = true;
        std::vector<std::byte> data(8192U);
        const auto dumped = dump_xmp_portable(store, data, xmp);
        ASSERT_EQ(dumped.status, XmpDumpStatus::Ok);
        const std::string_view packet(reinterpret_cast<const char*>(data.data()),
                                      static_cast<size_t>(dumped.written));
        EXPECT_NE(packet.find("Lumiere"), std::string_view::npos);
        EXPECT_NE(packet.find("one, two"), std::string_view::npos);
        EXPECT_NE(packet.find("Explicit"), std::string_view::npos);
    }

    TEST(NamedMetadata, GroupsAndExactCompanions)
    {
        const Field values[]
            = { { "Composite:GPSLatitude", "-33.75" },
                { "GPS:GPSLongitude", "151,30E" },
                { "GPS:GPSAltitude", "-8.5" },
                { "GPS:GPSAltitudeRef#", "1" },
                { "Composite:SubSecDateTimeOriginal",
                  "2023:09:23 11:12:13.00450+09:00" },
                { "ExifIFD:SubSecTimeOriginal", "00450" },
                { "ExifIFD:CreateDate", "2024-02-29T01:02:03Z" },
                { "IFD0:ModifyDate", "2024:02:29 01:02:03.09-05:30" },
                { "Composite:ISO", "102400" } };
        MetaStore store;
        const auto made = create_named_metadata(values, &store);
        ASSERT_TRUE(made.ok()) << made.failed_field << " "
                               << metadata_named_status_name(made.status) << " "
                               << static_cast<unsigned>(made.validation_issue);
        EXPECT_EQ(store.find_all(make_exif_tag_key_view("gpsifd", 0)).size(),
                  1U);
        EXPECT_EQ(text(store, make_exif_tag_key_view("gpsifd", 1)), "S");
        EXPECT_EQ(text(store, make_exif_tag_key_view("gpsifd", 3)), "E");
        const auto lat = store.find_all(make_exif_tag_key_view("gpsifd", 2));
        ASSERT_EQ(lat.size(), 1U);
        const auto data = store.arena().span(
            store.entry(lat.front()).value.data.span);
        std::array<URational, 3> dms {};
        ASSERT_EQ(data.size(), sizeof(dms));
        std::memcpy(dms.data(), data.data(), data.size());
        EXPECT_EQ(dms[0].numer, 33U);
        EXPECT_EQ(dms[1].numer, 45U);
        EXPECT_EQ(dms[2].numer, 0U);
        EXPECT_EQ(text(store, make_exif_tag_key_view("exififd", 0x9003)),
                  "2023:09:23 11:12:13");
        EXPECT_EQ(text(store, make_exif_tag_key_view("exififd", 0x9291)),
                  "00450");
        EXPECT_EQ(text(store, make_exif_tag_key_view("exififd", 0x9011)),
                  "+09:00");
        EXPECT_EQ(text(store, make_exif_tag_key_view("exififd", 0x9012)),
                  "+00:00");
        EXPECT_EQ(text(store, make_exif_tag_key_view("exififd", 0x9010)),
                  "-05:30");
        EXPECT_EQ(text(store, make_exif_tag_key_view("exififd", 0x9290)), "09");
        const auto iso = store.find_all(
            make_exif_tag_key_view("exififd", 0x8827));
        const auto speed = store.find_all(
            make_exif_tag_key_view("exififd", 0x8833));
        ASSERT_EQ(iso.size(), 1U);
        ASSERT_EQ(speed.size(), 1U);
        EXPECT_EQ(store.entry(iso.front()).value.data.u64, 65535U);
        EXPECT_EQ(store.entry(speed.front()).value.data.u64, 102400U);
        EXPECT_EQ(serialize_exif_tiff(store, {}).status,
                  ExifTiffSerializeStatus::OutputTruncated);
    }

    TEST(NamedMetadata, FailsAtomicallyAndReportsIndex)
    {
        const Field existing[] = { { "IFD0:Artist", "original" } };
        MetaStore output;
        ASSERT_TRUE(create_named_metadata(existing, &output).ok());
        struct Bad {
            Field field;
            Status status;
        };
        const Bad cases[] = {
            { { "ExifIFD:ExposureTime", "1/0" }, Status::InvalidValue },
            { { "ExifIFD:ExposureTime", "-1" }, Status::InvalidValue },
            { { "IFD0:ExposureTime", "1/125" }, Status::UnknownName },
            { { "IFD0:StripOffsets", "123" }, Status::UnknownName },
            { { "IFD0:BitsPerSample", "16" }, Status::UnknownName },
            { { "IFD0:Compression", "1" }, Status::UnknownName },
            { { "ExifIFD:PixelXDimension", "123" }, Status::UnknownName },
            { { "ExifIFD:ISO", "65536" }, Status::OutOfRange },
            { { "IFD0:Orientation#", "9" }, Status::OutOfRange },
            { { "IFD0:XResolution", "0" }, Status::OutOfRange },
            { { "ExifIFD:Flash#", "2" }, Status::OutOfRange },
            { { "ExifIFD:LensInfo", "24 70 2.8" }, Status::InvalidValue },
            { { "ExifIFD:LensInfo", "24 70 2.8 4 5" }, Status::InvalidValue },
            { { "ExifIFD:LensInfo", "24 70 2.8 1/0" }, Status::InvalidValue },
            { { "GPS:GPSTimeStamp", "12:65:00" }, Status::InvalidValue },
            { { "GPS:GPSDateStamp", "2025:02:29" }, Status::InvalidValue },
            { { "GPS:GPSSpeed", "0" }, Status::Conflict },
            { { "GPS:GPSDestDistanceRef", "K" }, Status::Conflict },
            { { "GPS:GPSMeasureMode", "4" }, Status::InvalidValue },
            { { "IPTC:Urgency", "9" }, Status::InvalidValue },
            { { "XMP-xmpRights:Marked", "perhaps" }, Status::InvalidValue },
            { { "XMP-xmpMM:DocumentID", "not a URI" }, Status::InvalidValue },
            { { "XMP-xmp:CreateDate", "2024-13-01" }, Status::InvalidValue },
            { { "ExifIFD:WhiteBalance", "M" }, Status::InvalidValue },
            { { "ExifIFD:WhiteBalance#", "Manual" }, Status::InvalidValue },
            { { "ExifIFD:WhiteBalance", "65535" }, Status::OutOfRange },
            { { "ExifIFD:ExposureCompensation", "-2147483649/1" },
              Status::OutOfRange },
            { { "ExifIFD:ExposureTime", "1/4294967296" }, Status::OutOfRange },
            { { "ExifIFD:DateTimeOriginal", "2023:02:29 09:11:31" },
              Status::InvalidValue },
            { { "ExifIFD:DateTimeOriginal", "2026-03-28T09:00:00.1234567890Z" },
              Status::InvalidValue },
            { { "ExifIFD:OffsetTimeOriginal", "+24:00" }, Status::InvalidValue },
            { { "GPS:GPSLatitude", "-90.00001" }, Status::OutOfRange },
            { { "GPS:GPSLongitude", "181" }, Status::OutOfRange },
            { { "GPS:GPSAltitudeRef", "1" }, Status::Conflict },
            { { "XMP-dc:Title-en-", "bad" }, Status::InvalidValue },
            { { "XMP-dc:Title-en][2]", "no" }, Status::InvalidValue },
            { { "XMP-dc:Title", std::string_view("a\0b", 3) },
              Status::InvalidValue },
            { { "IPTC:Country-PrimaryLocationCode", "JP1" },
              Status::InvalidValue },
            { { "IPTC:By-line", "123456789012345678901234567890123" },
              Status::LimitExceeded },
            { { "exif:Artist", "other" }, Status::Duplicate },
        };
        for (const Bad& bad : cases) {
            const Field fields[] = { { "IFD0:Artist", "new" }, bad.field };
            const auto result    = create_named_metadata(fields, &output);
            EXPECT_EQ(result.status, bad.status) << bad.field.name;
            EXPECT_EQ(result.failed_field, 1U) << bad.field.name;
            EXPECT_EQ(result.entries_created, 0U);
            ASSERT_EQ(output.entries().size(), 1U);
            EXPECT_EQ(text(output, make_exif_tag_key_view("ifd0", 0x13b)),
                      "original");
        }
        const Field alias[] = { { "ExifIFD:ISO", "200" },
                                { "EXIF:ISOSpeedRatings", "200" } };
        EXPECT_EQ(create_named_metadata(alias, &output).status,
                  Status::Duplicate);
        const Field language[] = { { "XMP-dc:Title-fr", "A" },
                                   { "XMP-dc:Title-FR", "B" } };
        EXPECT_EQ(create_named_metadata(language, &output).status,
                  Status::Duplicate);
        const Field gps[] = { { "GPS:GPSLatitudeRef", "N" },
                              { "GPS:GPSLatitude", "-12" } };
        EXPECT_EQ(create_named_metadata(gps, &output).status, Status::Conflict);
        const Field zone[]
            = { { "ExifIFD:OffsetTimeOriginal", "+01:00" },
                { "ExifIFD:DateTimeOriginal", "2024-05-01T10:09:00Z" } };
        EXPECT_EQ(create_named_metadata(zone, &output).status,
                  Status::Conflict);
        const Field speed[] = { { "ExifIFD:ISO", "400" },
                                { "ExifIFD:SensitivityType", "3" },
                                { "ExifIFD:ISOSpeed", "500" } };
        EXPECT_EQ(create_named_metadata(speed, &output).status,
                  Status::Conflict);
        EXPECT_EQ(text(output, make_exif_tag_key_view("ifd0", 0x13b)),
                  "original");
        EXPECT_EQ(create_named_metadata({}, nullptr).status,
                  Status::NullOutput);
    }

    TEST(NamedMetadata, LimitsCountNamesAndValues)
    {
        MetaStore store;
        const Field fields[] = { { "IFD0:Artist", "abc" } };
        MetadataNamedOptions limits;
        limits.max_text_bytes = fields[0].name.size() + fields[0].value.size();
        ASSERT_TRUE(create_named_metadata(fields, &store, limits).ok());
        --limits.max_text_bytes;
        EXPECT_EQ(create_named_metadata(fields, &store, limits).status,
                  Status::LimitExceeded);
        limits            = {};
        limits.max_fields = 0U;
        EXPECT_EQ(create_named_metadata(fields, &store, limits).status,
                  Status::LimitExceeded);
        EXPECT_TRUE(create_named_metadata({}, &store, limits).ok());
        EXPECT_TRUE(store.entries().empty());
        limits.max_fields = kMetadataCreationMaxFields + 1U;
        EXPECT_EQ(create_named_metadata(fields, &store, limits).status,
                  Status::InvalidOptions);
    }

    TEST(NamedMetadata, SynchronizesOnlySupportedGroupsWithoutPartialOutput)
    {
        const Field fields[]
            = { { "IFD0:Artist", "Jane" },
                { "IPTC:City", "Rome" },
                { "XMP-photoshop:Credit", "Agency" },
                { "XMP-xmp:CreateDate", "2024-01-02T00:01:02Z" } };
        MetaStore store;
        MetadataNamedOptions options;
        options.synchronize = true;
        const auto result   = create_named_metadata(fields, &store, options);
        ASSERT_TRUE(result.ok()) << metadata_named_status_name(result.status);
        EXPECT_EQ(result.entries_created, store.entries().size());
        EXPECT_EQ(text(store, make_xmp_property_key_view(kDc, "creator[1]")),
                  "Jane");
        EXPECT_EQ(text(store, make_xmp_property_key_view(
                                  "http://ns.adobe.com/photoshop/1.0/", "City")),
                  "Rome");
        EXPECT_EQ(text(store, make_exif_tag_key_view("exififd", 0x9004U)),
                  "2024:01:02 00:01:02");
        EXPECT_EQ(text(store, make_exif_tag_key_view("exififd", 0x9012U)),
                  "+00:00");
        EXPECT_TRUE(
            store.find_all(make_exif_tag_key_view("exififd", 0x9292U)).empty());
        for (const auto& entry : store.entries())
            EXPECT_FALSE(any(entry.flags, EntryFlags::Deleted));
        for (const auto dataset : { 80U, 90U, 110U, 62U, 63U })
            EXPECT_EQ(store
                          .find_all(make_iptc_dataset_key_view(
                              2U, static_cast<uint16_t>(dataset)))
                          .size(),
                      1U);
        const auto original_count = store.entries().size();
        const auto check = [&](std::span<const Field> request, Status expected,
                               uint32_t index) {
            const auto bad = create_named_metadata(request, &store, options);
            EXPECT_EQ(bad.status, expected);
            EXPECT_EQ(bad.failed_field, index);
            EXPECT_EQ(bad.entries_created, 0U);
            EXPECT_EQ(store.entries().size(), original_count);
            EXPECT_EQ(text(store, make_exif_tag_key_view("ifd0", 0x013b)),
                      "Jane");
        };
        const Field contradict[] = { { "XMP-dc:Title", "One" },
                                     { "IPTC:ObjectName", "Two" } };
        check(contradict, Status::Conflict, 1U);
        const Field places[] = { { "IPTC:City", "Rome" },
                                 { "XMP-photoshop:City", "Bern" } };
        check(places, Status::Conflict, 1U);
        const Field precision[]
            = { { "ExifIFD:CreateDate", "2024:01:02 00:01:02.009Z" } };
        check(precision, Status::Unsupported, 0U);
        const std::string too_long(33U, 'a');
        const Field long_city[] = { { "XMP-photoshop:City", too_long } };
        check(long_city, Status::LimitExceeded, 0U);
        options.max_fields = 2U;
        check(fields, Status::LimitExceeded, 2U);
    }

}  // namespace
}  // namespace openmeta
