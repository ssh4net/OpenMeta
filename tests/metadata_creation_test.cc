// SPDX-License-Identifier: Apache-2.0

#include "openmeta/meta_flags.h"
#include "openmeta/meta_key.h"
#include "openmeta/meta_store.h"
#include "openmeta/meta_value.h"
#include "openmeta/metadata_creation.h"
#include "openmeta/metadata_query.h"
#include "openmeta/metadata_transfer.h"
#include "openmeta/xmp_dump.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    static std::string_view arena_string(const ByteArena& arena,
                                         ByteSpan span) noexcept
    {
        const std::span<const std::byte> bytes = arena.span(span);
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

    static std::string dump_created_xmp(const MetaStore& store)
    {
        XmpPortableOptions options;
        options.include_exif         = false;
        options.include_iptc         = false;
        options.include_existing_xmp = true;

        std::vector<std::byte> out(16384U);
        const XmpDumpResult result = dump_xmp_portable(store, out, options);
        EXPECT_EQ(result.status, XmpDumpStatus::Ok);
        return std::string(reinterpret_cast<const char*>(out.data()),
                           static_cast<size_t>(result.written));
    }

    TEST(MetadataCreation, BuildsFinalizedPortableXmpStore)
    {
        const std::array fields = {
            make_metadata_creation_text(MetadataCreationFieldKind::Title,
                                        "Evening frame"),
            make_metadata_creation_text(MetadataCreationFieldKind::Description,
                                        "City lights"),
            make_metadata_creation_text(MetadataCreationFieldKind::Creator,
                                        "Alice"),
            make_metadata_creation_text(MetadataCreationFieldKind::Creator,
                                        "Bob"),
            make_metadata_creation_text(MetadataCreationFieldKind::Keyword,
                                        "night"),
            make_metadata_creation_text(MetadataCreationFieldKind::Keyword,
                                        "street"),
            make_metadata_creation_text(MetadataCreationFieldKind::Copyright,
                                        "Copyright 2026"),
            make_metadata_creation_text(
                MetadataCreationFieldKind::RightsUsageTerms,
                "Licensed use only"),
            make_metadata_creation_text(MetadataCreationFieldKind::Credit,
                                        "OpenMeta News"),
            make_metadata_creation_text(MetadataCreationFieldKind::CameraMake,
                                        "Example Camera"),
            make_metadata_creation_i32(MetadataCreationFieldKind::Rating, 5),
            make_metadata_creation_u32(MetadataCreationFieldKind::Orientation,
                                       6U),
            make_metadata_creation_u32(MetadataCreationFieldKind::PixelWidth,
                                       6000U),
            make_metadata_creation_u32(MetadataCreationFieldKind::IsoSensitivity,
                                       400U),
            make_metadata_creation_urational(
                MetadataCreationFieldKind::ExposureTime, 1U, 125U),
            make_metadata_creation_urational(MetadataCreationFieldKind::FNumber,
                                             28U, 10U),
            make_metadata_creation_urational(
                MetadataCreationFieldKind::FocalLength, 50U, 1U),
        };

        MetadataCreationRequest request;
        request.fields = fields;
        MetaStore store;
        const MetadataCreationResult result = create_metadata(request, &store);

        ASSERT_EQ(result.status, MetadataCreationStatus::Ok);
        EXPECT_EQ(result.field_count, fields.size());
        EXPECT_EQ(result.entries_created, fields.size());
        EXPECT_EQ(result.failed_field_index,
                  kInvalidMetadataCreationFieldIndex);
        ASSERT_EQ(store.block_count(), 1U);
        ASSERT_EQ(store.entries().size(), fields.size());

        for (uint32_t i = 0U; i < store.entries().size(); ++i) {
            const Entry& entry = store.entry(i);
            EXPECT_EQ(entry.key.kind, MetaKeyKind::XmpProperty);
            EXPECT_EQ(entry.origin.block, 0U);
            EXPECT_EQ(entry.origin.order_in_block, i);
            EXPECT_TRUE(any(entry.flags, EntryFlags::Dirty));
            EXPECT_FALSE(any(entry.flags, EntryFlags::Derived));
        }

        EXPECT_EQ(
            arena_string(store.arena(),
                         store.entry(2U).key.data.xmp_property.property_path),
            "creator[1]");
        EXPECT_EQ(
            arena_string(store.arena(),
                         store.entry(3U).key.data.xmp_property.property_path),
            "creator[2]");
        EXPECT_EQ(
            arena_string(store.arena(),
                         store.entry(4U).key.data.xmp_property.property_path),
            "subject[1]");
        EXPECT_EQ(store.entry(10U).value.elem_type, MetaElementType::I32);
        EXPECT_EQ(store.entry(10U).value.data.i64, 5);
        EXPECT_EQ(store.entry(14U).value.elem_type, MetaElementType::URational);
        EXPECT_EQ(store.entry(14U).value.data.ur.numer, 1U);
        EXPECT_EQ(store.entry(14U).value.data.ur.denom, 125U);

        const std::string xmp = dump_created_xmp(store);
        EXPECT_NE(xmp.find("<dc:title>"), std::string::npos);
        EXPECT_NE(xmp.find(
                      "<rdf:li xml:lang=\"x-default\">Evening frame</rdf:li>"),
                  std::string::npos);
        EXPECT_NE(xmp.find("<dc:creator>"), std::string::npos);
        EXPECT_NE(xmp.find("<rdf:Seq>"), std::string::npos);
        EXPECT_NE(xmp.find("<rdf:li>Alice</rdf:li>"), std::string::npos);
        EXPECT_NE(xmp.find("<dc:subject>"), std::string::npos);
        EXPECT_NE(xmp.find("<rdf:Bag>"), std::string::npos);
        EXPECT_NE(xmp.find("<rdf:li>street</rdf:li>"), std::string::npos);
        EXPECT_NE(xmp.find("<xmp:Rating>5</xmp:Rating>"), std::string::npos);
        EXPECT_NE(xmp.find("<tiff:Orientation>6</tiff:Orientation>"),
                  std::string::npos);
        EXPECT_NE(xmp.find("<exif:ExposureTime>1/125</exif:ExposureTime>"),
                  std::string::npos);

        const MetadataQueryResult descriptive = query_descriptive_metadata(
            store);
        EXPECT_GE(descriptive.matches.size(), 8U);

        PrepareTransferRequest transfer_request;
        transfer_request.target_format      = TransferTargetFormat::Jpeg;
        transfer_request.include_exif_app1  = false;
        transfer_request.include_icc_app2   = false;
        transfer_request.include_iptc_app13 = false;
        transfer_request.xmp_project_exif   = false;
        transfer_request.xmp_project_iptc   = false;

        PreparedTransferBundle bundle;
        const PrepareTransferResult prepared
            = prepare_metadata_for_target(store, transfer_request, &bundle);
        ASSERT_EQ(prepared.status, TransferStatus::Ok);
        ASSERT_EQ(bundle.blocks.size(), 1U);
        EXPECT_EQ(bundle.blocks[0].kind, TransferBlockKind::Xmp);
        const std::string_view prepared_xmp(
            reinterpret_cast<const char*>(bundle.blocks[0].payload.data()),
            bundle.blocks[0].payload.size());
        EXPECT_NE(prepared_xmp.find("<dc:title>"), std::string_view::npos);
        EXPECT_NE(prepared_xmp.find("<xmp:Rating>5</xmp:Rating>"),
                  std::string_view::npos);
        EXPECT_EQ(prepared_xmp.find("<tiff:Orientation>"),
                  std::string_view::npos);
    }

    TEST(MetadataCreation, RoundsBinary64GpsAnglesOnceToEven)
    {
        const MetadataCreationField even_tie = make_metadata_creation_angle(
            MetadataCreationFieldKind::GpsLatitude, 7.03125, 0U);
        ASSERT_TRUE(even_tie.gps_angle.valid);
        EXPECT_EQ(even_tie.gps_angle.degrees, 7U);
        EXPECT_EQ(even_tie.gps_angle.minutes, 1U);
        EXPECT_EQ(even_tie.gps_angle.seconds.numer, 52U);
        EXPECT_EQ(even_tie.gps_angle.seconds.denom, 1U);
        EXPECT_EQ(even_tie.gps_angle.hemisphere, 'N');

        const MetadataCreationField odd_tie = make_metadata_creation_angle(
            MetadataCreationFieldKind::GpsLatitude, 21.09375, 0U);
        ASSERT_TRUE(odd_tie.gps_angle.valid);
        EXPECT_EQ(odd_tie.gps_angle.degrees, 21U);
        EXPECT_EQ(odd_tie.gps_angle.minutes, 5U);
        EXPECT_EQ(odd_tie.gps_angle.seconds.numer, 38U);
        EXPECT_EQ(odd_tie.gps_angle.seconds.denom, 1U);

        const MetadataCreationField carried = make_metadata_creation_angle(
            MetadataCreationFieldKind::GpsLatitude, std::nextafter(90.0, 0.0),
            0U);
        ASSERT_TRUE(carried.gps_angle.valid);
        EXPECT_EQ(carried.gps_angle.degrees, 90U);
        EXPECT_EQ(carried.gps_angle.minutes, 0U);
        EXPECT_EQ(carried.gps_angle.seconds.numer, 0U);
        EXPECT_EQ(carried.gps_angle.hemisphere, 'N');

        const MetadataCreationField negative_zero = make_metadata_creation_angle(
            MetadataCreationFieldKind::GpsLongitude, -0.0, 7U);
        ASSERT_TRUE(negative_zero.gps_angle.valid);
        EXPECT_EQ(negative_zero.gps_angle.degrees, 0U);
        EXPECT_EQ(negative_zero.gps_angle.minutes, 0U);
        EXPECT_EQ(negative_zero.gps_angle.seconds.numer, 0U);
        EXPECT_EQ(negative_zero.gps_angle.seconds.denom, 1U);
        EXPECT_EQ(negative_zero.gps_angle.hemisphere, 'W');

        const MetadataCreationField seven_digits = make_metadata_creation_angle(
            MetadataCreationFieldKind::GpsLatitude, 38.7177288896667, 7U);
        ASSERT_TRUE(seven_digits.gps_angle.valid);
        EXPECT_EQ(seven_digits.gps_angle.degrees, 38U);
        EXPECT_EQ(seven_digits.gps_angle.minutes, 43U);
        EXPECT_EQ(seven_digits.gps_angle.seconds.numer, 9560007U);
        EXPECT_EQ(seven_digits.gps_angle.seconds.denom, 2500000U);

        EXPECT_FALSE(make_metadata_creation_angle(
                         MetadataCreationFieldKind::GpsLatitude,
                         std::numeric_limits<double>::infinity(), 3U)
                         .gps_angle.valid);
        EXPECT_FALSE(
            make_metadata_creation_angle(MetadataCreationFieldKind::GpsLatitude,
                                         90.0001, 3U)
                .gps_angle.valid);
        EXPECT_FALSE(
            make_metadata_creation_angle(MetadataCreationFieldKind::GpsLatitude,
                                         45.0, 8U)
                .gps_angle.valid);
    }

    TEST(MetadataCreation, PreservesExactGpsRationalsAndAltitudeReference)
    {
        const MetadataCreationField exact_angle
            = make_metadata_creation_angle_dms(
                MetadataCreationFieldKind::GpsLatitude, 12U, 34U, 1U, 8U, 'S');
        ASSERT_TRUE(exact_angle.gps_angle.valid);
        EXPECT_EQ(exact_angle.gps_angle.seconds.numer, 1U);
        EXPECT_EQ(exact_angle.gps_angle.seconds.denom, 8U);
        EXPECT_EQ(exact_angle.gps_angle.hemisphere, 'S');
        EXPECT_FALSE(
            make_metadata_creation_angle_dms(
                MetadataCreationFieldKind::GpsLatitude, 12U, 34U, 1U, 3U, 'S')
                .gps_angle.valid);

        const MetadataCreationField altitude
            = make_metadata_creation_altitude(-33.05, 2U);
        ASSERT_TRUE(altitude.gps_altitude.valid);
        EXPECT_EQ(altitude.gps_altitude.magnitude.numer, 661U);
        EXPECT_EQ(altitude.gps_altitude.magnitude.denom, 20U);
        EXPECT_EQ(altitude.gps_altitude.reference, 1U);

        const MetadataCreationField exact_altitude
            = make_metadata_creation_altitude_rational(2469U, 20U, 0U);
        ASSERT_TRUE(exact_altitude.gps_altitude.valid);
        EXPECT_EQ(exact_altitude.gps_altitude.magnitude.numer, 2469U);
        EXPECT_EQ(exact_altitude.gps_altitude.magnitude.denom, 20U);
        EXPECT_EQ(exact_altitude.gps_altitude.reference, 0U);
        EXPECT_FALSE(make_metadata_creation_altitude_rational(1U, 0U, 0U)
                         .gps_altitude.valid);
        EXPECT_FALSE(make_metadata_creation_altitude_rational(1U, 2U, 2U)
                         .gps_altitude.valid);
        ASSERT_TRUE(
            make_metadata_creation_direction(0U, 1U, 'T').gps_direction.valid);
        EXPECT_FALSE(
            make_metadata_creation_direction(360U, 1U, 'T').gps_direction.valid);
        EXPECT_FALSE(
            make_metadata_creation_direction(720U, 2U, 'M').gps_direction.valid);
    }

    TEST(MetadataCreation, CreatesGpsFieldsAsCanonicalExpandedProperties)
    {
        const std::array fields = {
            make_metadata_creation_angle(MetadataCreationFieldKind::GpsLatitude,
                                         38.7177288896667, 7U),
            make_metadata_creation_text(MetadataCreationFieldKind::GpsLongitude,
                                        "9,7,27.125W"),
            make_metadata_creation_altitude(-33.05, 2U),
            make_metadata_creation_text(MetadataCreationFieldKind::GpsTimestamp,
                                        "2024-03-01T00:30:12.125+01:00"),
            make_metadata_creation_direction(91U, 2U, 'M'),
            make_metadata_creation_urational(
                MetadataCreationFieldKind::GpsHorizontalError, 5U, 2U),
            make_metadata_creation_text(MetadataCreationFieldKind::GpsMapDatum,
                                        "WGS-84"),
            make_metadata_creation_u32(
                MetadataCreationFieldKind::FocalLengthIn35mmFilm, 35U),
        };
        MetadataCreationRequest request;
        request.fields = fields;
        MetaStore store;
        const MetadataCreationResult result = create_metadata(request, &store);
        ASSERT_EQ(result.status, MetadataCreationStatus::Ok);
        EXPECT_EQ(result.field_count, 8U);
        EXPECT_EQ(result.entries_created, 10U);
        ASSERT_EQ(store.entries().size(), 10U);
        const std::string xmp = dump_created_xmp(store);
        EXPECT_NE(xmp.find(
                      "<exif:GPSLatitude>38,43,3.8240028N</exif:GPSLatitude>"),
                  std::string::npos);
        EXPECT_NE(xmp.find("<exif:GPSAltitude>661/20</exif:GPSAltitude>"),
                  std::string::npos);
        EXPECT_NE(xmp.find("<exif:GPSAltitudeRef>1</exif:GPSAltitudeRef>"),
                  std::string::npos);
        EXPECT_NE(xmp.find("<exif:GPSImgDirection>91/2</exif:GPSImgDirection>"),
                  std::string::npos);
        EXPECT_NE(xmp.find(
                      "<exif:GPSImgDirectionRef>M</exif:GPSImgDirectionRef>"),
                  std::string::npos);
        EXPECT_NE(xmp.find("<exif:GPSTimeStamp>"), std::string::npos);
        EXPECT_NE(
            xmp.find(
                "<exif:GPSHPositioningError>5/2</exif:GPSHPositioningError>"),
            std::string::npos);
        EXPECT_NE(xmp.find("<exif:GPSMapDatum>WGS-84</exif:GPSMapDatum>"),
                  std::string::npos);
        EXPECT_NE(
            xmp.find(
                "<exif:FocalLengthIn35mmFormat>35</exif:FocalLengthIn35mmFormat>"),
            std::string::npos);
    }

    TEST(MetadataCreation, CreatesLensDistanceSourceAndDateFields)
    {
        const std::array fields = {
            make_metadata_creation_text(MetadataCreationFieldKind::LensMake,
                                        "Sigma"),
            make_metadata_creation_text(MetadataCreationFieldKind::LensModel,
                                        "24mm f/1.4"),
            make_metadata_creation_urational(
                MetadataCreationFieldKind::SubjectDistance, 175U, 2U),
            make_metadata_creation_text(
                MetadataCreationFieldKind::DigitalSourceType,
                "http://cv.iptc.org/newscodes/digitalsourcetype/digitalCreation"),
            make_metadata_creation_text(MetadataCreationFieldKind::CreateDate,
                                        "2024-02-29"),
            make_metadata_creation_text(
                MetadataCreationFieldKind::DateTimeOriginal,
                "2024-02-29T23:59:58.123456789-08:30"),
            make_metadata_creation_text(MetadataCreationFieldKind::ModifyDate,
                                        "2024-02-29T06:41:42Z"),
        };
        MetadataCreationRequest request;
        request.fields = fields;
        MetaStore store;
        const MetadataCreationResult result = create_metadata(request, &store);
        ASSERT_EQ(result.status, MetadataCreationStatus::Ok);
        ASSERT_EQ(result.entries_created, fields.size());

        const std::string xmp = dump_created_xmp(store);
        EXPECT_NE(xmp.find("<exifEX:LensMake>Sigma</exifEX:LensMake>"),
                  std::string::npos);
        EXPECT_NE(xmp.find("<exifEX:LensModel>24mm f/1.4</exifEX:LensModel>"),
                  std::string::npos);
        EXPECT_NE(xmp.find("<exif:SubjectDistance>175/2</exif:SubjectDistance>"),
                  std::string::npos);
        EXPECT_NE(xmp.find("<Iptc4xmpExt:DigitalSourceType>http://cv.iptc.org/"
                           "newscodes/digitalsourcetype/digitalCreation</"
                           "Iptc4xmpExt:DigitalSourceType>"),
                  std::string::npos);
        EXPECT_NE(xmp.find("<xmp:CreateDate>2024-02-29</xmp:CreateDate>"),
                  std::string::npos);
        EXPECT_NE(xmp.find("<exif:DateTimeOriginal>2024-02-29T23:59:58."
                           "123456789-08:30</exif:DateTimeOriginal>"),
                  std::string::npos);
        EXPECT_NE(xmp.find(
                      "<xmp:ModifyDate>2024-02-29T06:41:42Z</xmp:ModifyDate>"),
                  std::string::npos);
        EXPECT_STREQ(metadata_creation_field_kind_name(
                         MetadataCreationFieldKind::LensMake),
                     "lens_make");
        EXPECT_STREQ(metadata_creation_field_kind_name(
                         MetadataCreationFieldKind::LensModel),
                     "lens_model");
        EXPECT_STREQ(metadata_creation_field_kind_name(
                         MetadataCreationFieldKind::SubjectDistance),
                     "subject_distance");
        EXPECT_STREQ(metadata_creation_field_kind_name(
                         MetadataCreationFieldKind::DigitalSourceType),
                     "digital_source_type");
    }

    TEST(MetadataCreation, RejectsInvalidLogicalDateDistanceAndSourceType)
    {
        const std::array invalid_fields = {
            make_metadata_creation_text(MetadataCreationFieldKind::CreateDate,
                                        "2023-02-29"),
            make_metadata_creation_text(
                MetadataCreationFieldKind::DateTimeOriginal,
                "2024-02-29T12:00:00+24:00"),
            make_metadata_creation_text(MetadataCreationFieldKind::ModifyDate,
                                        "2024-02-29T12:00:00.1234567890Z"),
            make_metadata_creation_text(
                MetadataCreationFieldKind::DigitalSourceType,
                "https://cv.iptc.org/newscodes/digitalsourcetype/digitalCreation"),
            make_metadata_creation_text(
                MetadataCreationFieldKind::DigitalSourceType,
                "http://cv.iptc.org/newscodes/digitalsourcetype/.."),
            make_metadata_creation_text(
                MetadataCreationFieldKind::DigitalSourceType,
                "http://cv.iptc.org/newscodes/digitalsourcetype/."),
            make_metadata_creation_text(
                MetadataCreationFieldKind::DigitalSourceType,
                "http://cv.iptc.org/newscodes/digitalsourcetype/digitalCreation?x=1"),
            make_metadata_creation_text(
                MetadataCreationFieldKind::DigitalSourceType,
                "http://cv.iptc.org/newscodes/digitalsourcetype/digitalCreation#term"),
            make_metadata_creation_urational(
                MetadataCreationFieldKind::SubjectDistance, 0U, 1U),
            make_metadata_creation_urational(
                MetadataCreationFieldKind::SubjectDistance, UINT32_MAX, 2U),
        };
        const std::array sentinel_fields = {
            make_metadata_creation_text(MetadataCreationFieldKind::Title,
                                        "Preserve output"),
        };
        MetadataCreationRequest sentinel_request;
        sentinel_request.fields = sentinel_fields;
        MetaStore store;
        ASSERT_EQ(create_metadata(sentinel_request, &store).status,
                  MetadataCreationStatus::Ok);
        const std::string preserved_xmp = dump_created_xmp(store);
        for (const MetadataCreationField& field : invalid_fields) {
            MetadataCreationRequest request;
            request.fields = std::span<const MetadataCreationField>(&field, 1U);
            EXPECT_EQ(create_metadata(request, &store).status,
                      MetadataCreationStatus::InvalidValue);
            EXPECT_EQ(dump_created_xmp(store), preserved_xmp);
        }

        const std::array wrong_value_kind_fields = {
            make_metadata_creation_text(MetadataCreationFieldKind::LensMake,
                                        "Valid preceding field"),
            make_metadata_creation_text(
                MetadataCreationFieldKind::SubjectDistance, "not a rational"),
        };
        MetadataCreationRequest wrong_value_kind_request;
        wrong_value_kind_request.fields = wrong_value_kind_fields;
        EXPECT_EQ(create_metadata(wrong_value_kind_request, &store).status,
                  MetadataCreationStatus::WrongValueKind);
        EXPECT_EQ(dump_created_xmp(store), preserved_xmp);
    }

    TEST(MetadataCreation, AcceptsHierarchicalDateFormsForEveryDateField)
    {
        constexpr std::array date_kinds = {
            MetadataCreationFieldKind::CreateDate,
            MetadataCreationFieldKind::DateTimeOriginal,
            MetadataCreationFieldKind::ModifyDate,
        };
        constexpr std::array date_values = {
            std::string_view("2024"),
            std::string_view("2024-02"),
            std::string_view("2024-02-29"),
        };
        for (const MetadataCreationFieldKind kind : date_kinds) {
            for (const std::string_view value : date_values) {
                const std::array fields = {
                    make_metadata_creation_text(kind, value),
                };
                MetadataCreationRequest request;
                request.fields = fields;
                MetaStore store;
                EXPECT_EQ(create_metadata(request, &store).status,
                          MetadataCreationStatus::Ok);
            }
        }
    }

    TEST(MetadataCreation, AcceptsUnlistedSafeIptcDigitalSourceToken)
    {
        const std::array fields = { make_metadata_creation_text(
            MetadataCreationFieldKind::DigitalSourceType,
            "http://cv.iptc.org/newscodes/digitalsourcetype/futureTerm_2027") };
        MetadataCreationRequest request;
        request.fields = fields;
        MetaStore store;
        EXPECT_EQ(create_metadata(request, &store).status,
                  MetadataCreationStatus::Ok);
    }

    TEST(MetadataCreation, ExactGpsFormattingAlsoValidatesPublicRationals)
    {
        std::array fields = { make_metadata_creation_angle(
            MetadataCreationFieldKind::GpsLatitude, 45.0, 2U) };
        MetadataCreationRequest request;
        request.fields = fields;
        MetaStore store;
        fields[0].gps_angle.seconds = { 3U, 6U };
        ASSERT_EQ(create_metadata(request, &store).status,
                  MetadataCreationStatus::Ok);
        const auto xmp = dump_created_xmp(store);
        EXPECT_NE(xmp.find("<exif:GPSLatitude>45,0,0.5N</exif:GPSLatitude>"),
                  std::string::npos);
        fields[0].gps_angle.seconds = { 1U, 3U };
        EXPECT_EQ(create_metadata(request, &store).status,
                  MetadataCreationStatus::InvalidValue);
        EXPECT_EQ(dump_created_xmp(store), xmp);
    }

    TEST(MetadataCreation, RejectsInvalidPublicGpsPayloadsAndFilmFocalLength)
    {
        MetadataCreationField invalid_angle = make_metadata_creation_angle(
            MetadataCreationFieldKind::GpsLatitude, 45.0, 2U);
        invalid_angle.gps_angle.valid   = true;
        invalid_angle.gps_angle.degrees = 91U;
        MetadataCreationField invalid_altitude
            = make_metadata_creation_altitude_rational(10U, 1U, 0U);
        invalid_altitude.gps_altitude.valid           = true;
        invalid_altitude.gps_altitude.magnitude.denom = 0U;
        MetadataCreationField invalid_direction
            = make_metadata_creation_direction(90U, 1U, 'T');
        invalid_direction.gps_direction.degrees = { 360U, 1U };
        const std::array invalid_fields         = { invalid_angle };
        MetadataCreationRequest invalid_request;
        invalid_request.fields = invalid_fields;
        MetaStore store;
        EXPECT_EQ(create_metadata(invalid_request, &store).status,
                  MetadataCreationStatus::InvalidValue);

        const std::array zero_focal = { make_metadata_creation_u32(
            MetadataCreationFieldKind::FocalLengthIn35mmFilm, 0U) };
        MetadataCreationRequest zero_request;
        zero_request.fields = zero_focal;
        // EXIF reserves zero for an unknown 35 mm equivalent.
        EXPECT_EQ(create_metadata(zero_request, &store).status,
                  MetadataCreationStatus::Ok);

        const std::array large_focal = { make_metadata_creation_u32(
            MetadataCreationFieldKind::FocalLengthIn35mmFilm, 65536U) };
        MetadataCreationRequest large_request;
        large_request.fields = large_focal;
        EXPECT_EQ(create_metadata(large_request, &store).status,
                  MetadataCreationStatus::InvalidValue);

        const std::array valid_altitude = { invalid_altitude };
        MetadataCreationRequest altitude_request;
        altitude_request.fields = valid_altitude;
        EXPECT_EQ(create_metadata(altitude_request, &store).status,
                  MetadataCreationStatus::InvalidValue);

        const std::array invalid_direction_fields = { invalid_direction };
        MetadataCreationRequest direction_request;
        direction_request.fields = invalid_direction_fields;
        EXPECT_EQ(create_metadata(direction_request, &store).status,
                  MetadataCreationStatus::InvalidValue);

        const std::array long_coordinate_fields = { make_metadata_creation_text(
            MetadataCreationFieldKind::GpsLongitude, "9,7,27.34186199996W") };
        MetadataCreationRequest long_coordinate_request;
        long_coordinate_request.fields = long_coordinate_fields;
        EXPECT_EQ(create_metadata(long_coordinate_request, &store).status,
                  MetadataCreationStatus::InvalidValue);
    }

    TEST(MetadataCreation, PreservesUnicodeText)
    {
        const std::array fields = {
            make_metadata_creation_text(MetadataCreationFieldKind::Title,
                                        "\xe5\xa4\x9c\xe6\x99\xaf"),
        };
        MetadataCreationRequest request;
        request.fields = fields;
        MetaStore store;
        const MetadataCreationResult result = create_metadata(request, &store);
        ASSERT_EQ(result.status, MetadataCreationStatus::Ok);

        const std::string xmp = dump_created_xmp(store);
        EXPECT_NE(xmp.find("\xe5\xa4\x9c\xe6\x99\xaf"), std::string::npos);
    }

    TEST(MetadataCreation, RejectsInvalidRequestsTransactionally)
    {
        MetaStore store;
        const BlockId original_block = store.add_block(BlockInfo {});
        ASSERT_NE(original_block, kInvalidBlockId);
        Entry original;
        original.key   = make_xmp_property_key(store.arena(),
                                               "http://ns.adobe.com/xap/1.0/",
                                               "Label");
        original.value = make_text(store.arena(), "keep", TextEncoding::Utf8);
        original.origin.block = original_block;
        ASSERT_NE(store.add_entry(original), kInvalidEntryId);
        store.finalize();

        const std::array duplicate_fields = {
            make_metadata_creation_text(MetadataCreationFieldKind::Title, "one"),
            make_metadata_creation_text(MetadataCreationFieldKind::Title, "two"),
        };
        MetadataCreationRequest duplicate_request;
        duplicate_request.fields = duplicate_fields;
        const MetadataCreationResult duplicate_result
            = create_metadata(duplicate_request, &store);
        EXPECT_EQ(duplicate_result.status,
                  MetadataCreationStatus::DuplicateSingleton);
        EXPECT_EQ(duplicate_result.failed_field_index, 1U);
        ASSERT_EQ(store.entries().size(), 1U);
        EXPECT_EQ(arena_string(store.arena(), store.entry(0U).value.data.span),
                  "keep");

        const std::array wrong_kind = {
            make_metadata_creation_text(MetadataCreationFieldKind::Orientation,
                                        "6"),
        };
        MetadataCreationRequest wrong_request;
        wrong_request.fields = wrong_kind;
        EXPECT_EQ(create_metadata(wrong_request, &store).status,
                  MetadataCreationStatus::WrongValueKind);

        const std::array empty_text = {
            make_metadata_creation_text(MetadataCreationFieldKind::Title, ""),
        };
        MetadataCreationRequest empty_request;
        empty_request.fields = empty_text;
        EXPECT_EQ(create_metadata(empty_request, &store).status,
                  MetadataCreationStatus::EmptyText);

        const std::string invalid_utf8("\xc0\xaf", 2U);
        const std::array invalid_text = {
            make_metadata_creation_text(MetadataCreationFieldKind::Title,
                                        invalid_utf8),
        };
        MetadataCreationRequest invalid_text_request;
        invalid_text_request.fields = invalid_text;
        EXPECT_EQ(create_metadata(invalid_text_request, &store).status,
                  MetadataCreationStatus::InvalidText);

        const std::array invalid_rating = {
            make_metadata_creation_i32(MetadataCreationFieldKind::Rating, 6),
        };
        MetadataCreationRequest invalid_rating_request;
        invalid_rating_request.fields = invalid_rating;
        EXPECT_EQ(create_metadata(invalid_rating_request, &store).status,
                  MetadataCreationStatus::InvalidValue);

        const std::array invalid_rational = {
            make_metadata_creation_urational(
                MetadataCreationFieldKind::ExposureTime, 1U, 0U),
        };
        MetadataCreationRequest invalid_rational_request;
        invalid_rational_request.fields = invalid_rational;
        EXPECT_EQ(create_metadata(invalid_rational_request, &store).status,
                  MetadataCreationStatus::InvalidValue);

        MetadataCreationRequest invalid_limits_request;
        invalid_limits_request.limits.max_fields = 0U;
        EXPECT_EQ(create_metadata(invalid_limits_request, &store).status,
                  MetadataCreationStatus::InvalidLimits);
        EXPECT_EQ(create_metadata(invalid_limits_request, nullptr).status,
                  MetadataCreationStatus::NullOutput);
    }

    TEST(MetadataCreation, EnforcesResourceLimits)
    {
        const std::array fields = {
            make_metadata_creation_text(MetadataCreationFieldKind::Title,
                                        "12345"),
        };
        MetadataCreationRequest text_limit_request;
        text_limit_request.fields                          = fields;
        text_limit_request.limits.max_text_bytes_per_field = 4U;
        MetaStore store;
        EXPECT_EQ(create_metadata(text_limit_request, &store).status,
                  MetadataCreationStatus::TextTooLong);

        std::vector<MetadataCreationField> many_fields(
            kMetadataCreationMaxFields + 1U,
            make_metadata_creation_text(MetadataCreationFieldKind::Creator,
                                        "creator"));
        MetadataCreationRequest field_limit_request;
        field_limit_request.fields = many_fields;
        EXPECT_EQ(create_metadata(field_limit_request, &store).status,
                  MetadataCreationStatus::TooManyFields);
    }

    TEST(MetadataCreation, EmptyRequestBuildsEmptyFinalizedStore)
    {
        MetaStore store;
        MetadataCreationRequest request;
        const MetadataCreationResult result = create_metadata(request, &store);
        EXPECT_EQ(result.status, MetadataCreationStatus::Ok);
        EXPECT_EQ(result.field_count, 0U);
        EXPECT_EQ(result.entries_created, 0U);
        EXPECT_EQ(store.block_count(), 0U);
        EXPECT_TRUE(store.entries().empty());
    }

    TEST(MetadataCreation, ExposesStableNames)
    {
        EXPECT_STREQ(metadata_creation_field_kind_name(
                         MetadataCreationFieldKind::RightsUsageTerms),
                     "rights_usage_terms");
        EXPECT_STREQ(metadata_creation_status_name(
                         MetadataCreationStatus::DuplicateSingleton),
                     "duplicate_singleton");
    }

}  // namespace
}  // namespace openmeta
