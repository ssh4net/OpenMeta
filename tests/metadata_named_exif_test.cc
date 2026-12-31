// SPDX-License-Identifier: Apache-2.0

#include "metadata_container_test_fixture.h"
#include "openmeta/metadata_create_only.h"
#include "openmeta/metadata_transfer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {
    using Field = MetadataAssignment;
    using Named = MetadataNamedStatus;
    using Edit  = MetadataCreateOnlyStatus;
    using Bytes = std::vector<std::byte>;

    static void check_comment(const MetaStore& store, std::string_view expected)
    {
        const auto matches = store.find_all(
            make_exif_tag_key_view("exififd", 0x9286U));
        ASSERT_EQ(matches.size(), 1U);
        const auto& value = store.entry(matches.front()).value;
        ASSERT_EQ(value.kind, MetaValueKind::Bytes);
        const auto raw = store.arena().span(value.data.span);
        ASSERT_EQ(raw.size(), expected.size());
        EXPECT_EQ(std::memcmp(raw.data(), expected.data(), expected.size()), 0);
    }

    TEST(NamedExif, UsesTheWholeRequestForVersionedText)
    {
        constexpr Field fields[] = {
            { "ExifIFD:ImageTitle", "Morning" },
            { "ExifIFD:Photographer", "L\xc3\xa9o" },
            { "ExifIFD:ImageEditingSoftware", "Editor" },
            { "ExifIFD:UserComment", "\xc3\xa9" },
            { "IFD0:Software", "Tool" },
            { "IFD0:Artist", "Author" },
            { "ExifIFD:ExifVersion", "0300" },
        };
        MetaStore store;
        ASSERT_TRUE(create_named_metadata(fields, &store).ok());
        check_comment(store, { "UNICODE\0\xc3\xa9", 10U });
        auto find = [&](uint16_t tag) {
            return store.find_all(make_exif_tag_key_view("exififd", tag));
        };
        ASSERT_EQ(find(0xa437U).size(), 1U);
        EXPECT_EQ(store.entry(find(0xa437U).front()).origin.wire_type.code,
                  129U);
        constexpr Field legacy[] = { { "ExifIFD:UserComment", "\xc3\xa9" },
                                     { "ExifIFD:ExifVersion", "0232" } };
        ASSERT_TRUE(create_named_metadata(legacy, &store).ok());
        check_comment(store, { "UNICODE\0\xff\xfe\xe9\0", 12U });
        constexpr Field missing_artist[] = { { "ExifIFD:ExifVersion", "0300" },
                                             { "ExifIFD:Photographer", "A" } };
        constexpr Field missing_software[]
            = { { "ExifIFD:ExifVersion", "0310" },
                { "ExifIFD:CameraFirmware", "Camera" } };
        for (auto request : { std::span<const Field>(missing_artist),
                              std::span<const Field>(missing_software) }) {
            const auto failed = create_named_metadata(request, &store);
            EXPECT_EQ(failed.status, Named::Conflict);
            EXPECT_EQ(failed.failed_field, 1U);
            check_comment(store, { "UNICODE\0\xff\xfe\xe9\0", 12U });
        }
    }

    TEST(NamedExif, InheritsImageContextAndRefusesVersionConflicts)
    {
        const auto source      = container_test::make_png_fixture();
        constexpr Field seed[] = { { "ExifIFD:ExifVersion", "0300" },
                                   { "IFD0:Artist", "Ann" },
                                   { "IFD0:Software", "App" } };
        Bytes tagged;
        ASSERT_TRUE(create_missing_metadata(source, seed, &tagged).ok());
        constexpr Field details[] = { { "ExifIFD:ImageEditor", "Pat" },
                                      { "ExifIFD:CameraFirmware", "V1" },
                                      { "ExifIFD:UserComment", "\xc3\xa9" },
                                      { "ExifIFD:DistortionCorrection", "1" } };
        Bytes edited;
        const auto result = create_missing_metadata(tagged, details, &edited);
        ASSERT_TRUE(result.ok())
            << metadata_create_only_status_name(result.status);
        EXPECT_EQ(result.created, 4U);
        const auto read = read_transfer_source_snapshot_bytes(edited, {});
        ASSERT_EQ(read.status, TransferStatus::Ok);
        check_comment(read.snapshot.store, { "UNICODE\0\xc3\xa9", 10U });
        const Bytes before     = edited;
        const Field conflict[] = { { "IFD0:Model", "B" },
                                   { "ExifIFD:ExifVersion", "0310" } };
        const auto failure = create_missing_metadata(tagged, conflict, &edited);
        EXPECT_EQ(failure.status, Edit::IncompatibleMetadata);
        EXPECT_EQ(failure.failed_field, 1U);
        EXPECT_EQ(edited, before);
        EXPECT_EQ(create_missing_metadata(source, details, &edited).status,
                  Edit::IncompatibleMetadata);
        EXPECT_EQ(edited, before);
        const auto replay = create_missing_metadata(edited, details, &edited);
        ASSERT_TRUE(replay.ok());
        EXPECT_EQ(edited, before);
    }

    TEST(NamedExif, ChecksSubjectsAgainstEncodedPixelEdges)
    {
        const auto source     = container_test::make_png_fixture();  // 2 by 2
        const Field request[] = { { "ExifIFD:SubjectLocation", "1 0" },
                                  { "ExifIFD:SubjectArea", "1 1 2 2" } };
        Bytes output;
        const auto result = create_missing_metadata(source, request, &output);
        ASSERT_TRUE(result.ok())
            << metadata_create_only_status_name(result.status);
        const Bytes before        = output;
        constexpr Field outside[] = { { "ExifIFD:SubjectLocation", "2 0" },
                                      { "ExifIFD:SubjectArea", "1 1 3" },
                                      { "ExifIFD:SubjectArea", "1 1 2 3" } };
        for (const auto& field : outside) {
            const Field edit[] = { { "IFD0:Artist", "Ann" }, field };
            const auto failed  = create_missing_metadata(source, edit, &output);
            EXPECT_EQ(failed.status, Edit::IncompatibleMetadata) << field.value;
            EXPECT_EQ(failed.failed_field, 1U);
            EXPECT_EQ(output, before);
        }
        const Field circle[] = { { "ExifIFD:SubjectArea", "1,1,2" } };
        EXPECT_TRUE(create_missing_metadata(source, circle, &output).ok());
    }

    TEST(NamedExif, AddingAVersionCannotReinterpretAnExistingComment)
    {
        const auto source    = container_test::make_jpeg_fixture();
        const Field fields[] = { { "ExifIFD:UserComment", "AB" } };
        Bytes input;
        ASSERT_TRUE(create_missing_metadata(source.bytes, fields, &input).ok());
        // The two bytes after UNICODE denote a single UTF-16 code unit in
        // legacy EXIF. A bare version upgrade would turn that into two letters.
        constexpr std::string_view ascii("ASCII\0\0\0AB", 10U);
        const auto needle   = std::as_bytes(std::span(ascii));
        const auto position = std::search(input.begin(), input.end(),
                                          needle.begin(), needle.end());
        ASSERT_NE(position, input.end());
        std::memcpy(&*position, "UNICODE\0", 8U);
        const Field upgrade[] = { { "ExifIFD:ExifVersion", "0300" } };
        Bytes output { std::byte { 7 } };
        EXPECT_EQ(create_missing_metadata(input, upgrade, &output).status,
                  Edit::IncompatibleMetadata);
        EXPECT_EQ(output, Bytes { std::byte { 7 } });
    }

    TEST(NamedExif, RejectsInvalidValuesAndRetainsThePreviousStore)
    {
        MetaStore store;
        constexpr Field seed[] = { { "ExifIFD:UserComment", "unchanged" } };
        ASSERT_TRUE(create_named_metadata(seed, &store).ok());
        constexpr Field bad[] = {
            { "ExifIFD:SubjectLocation", "1 2 3" },
            { "ExifIFD:SubjectLocation", "1 65536" },
            { "ExifIFD:SubjectArea", "0 1 0" },
            { "ExifIFD:SubjectArea", "0 0 2 2" },
            { "ExifIFD:SubjectArea", "2,,1" },
            { "ExifIFD:FlashpixVersion", "0101" },
            { "ExifIFD:LearningOptOutIn", "1 1" },
            { "ExifIFD:LearningOptOutIn", "0 1 0 2" },
            { "ExifIFD:LearningOptOutIn", "0 0 3" },
            { "ExifIFD:LearningOptOutIn", "0 3" },
            { "ExifIFD:DevelopmentType", "3 2" },
            { "ExifIFD:DevelopmentType", "256" },
            { "ExifIFD:DevelopmentType#", "1 2" },
            { "ExifIFD:ChromaticAberrationCorrection", "2" },
            { "ExifIFD:NoiseReduction", "4" },
            { "ExifIFD:CompositeImage#", "Unknown" },
            { "ExifIFD:ImageTitle", "\xef\xbb\xbfTitle" },
        };
        for (const auto& field : bad) {
            const Field fields[] = { { "ExifIFD:ExifVersion", "0310" }, field };
            const auto result    = create_named_metadata(fields, &store);
            EXPECT_FALSE(result.ok()) << field.name << '=' << field.value;
            EXPECT_EQ(result.failed_field, 1U) << field.name;
            check_comment(store, { "ASCII\0\0\0unchanged", 17U });
        }
        for (const auto version : { "030", "03000", "3.00", "0000" }) {
            const Field fields[] = { { "ExifIFD:ExifVersion", version } };
            EXPECT_EQ(create_named_metadata(fields, &store).status,
                      Named::InvalidValue);
        }
        for (const Field field :
             { Field { "ExifIFD:ImageTitle", "A" },
               Field { "IFD0:Make", "\xc3\xa9" },
               Field { "ExifIFD:NoiseReduction", "1" },
               Field { "ExifIFD:LearningOptOutIn", "0 1" } }) {
            const Field fields[] = { { "ExifIFD:ExifVersion", "0232" }, field };
            EXPECT_EQ(create_named_metadata(fields, &store).status,
                      Named::Conflict);
        }
        check_comment(store, { "ASCII\0\0\0unchanged", 17U });
    }

    TEST(NamedExif, CompositeAliasesAndMeasurementFailuresAreTransactional)
    {
        constexpr Field partial[] = { { "ExifIFD:CompositeImage", "2" } };
        const auto image          = container_test::make_png_fixture();
        Bytes first;
        ASSERT_TRUE(create_missing_metadata(image, partial, &first).ok());
        constexpr Field expanded[]
            = { { "EXIF:CompositeImage#", "2" },
                { "ExifIFD:SourceImageNumberOfCompositeImage", "4 2" } };
        Bytes second;
        const auto kept = create_missing_metadata(first, expanded, &second);
        ASSERT_TRUE(kept.ok()) << metadata_create_only_status_name(kept.status);
        EXPECT_EQ(first, second);
        EXPECT_EQ(kept.rejected, 1U);
        MetadataNamedOptions sync;
        sync.synchronize = true;
        EXPECT_EQ(create_missing_metadata(first, expanded, &second, sync).status,
                  Edit::IncompatibleMetadata);
        EXPECT_EQ(first, second);
        const Field invalid[] = { { "IFD0:Artist", "A" },
                                  { "ExifIFD:OECF/Columns", "1" },
                                  { "ExifIFD:OECF/Rows", "1" },
                                  { "ExifIFD:OECF/Names", "N" },
                                  { "ExifIFD:OECF/Values", "3/0" } };
        const auto failed = create_missing_metadata(first, invalid, &second);
        EXPECT_EQ(failed.status, Edit::NamedCreationFailed);
        EXPECT_NE(failed.failed_field, 0U);
        EXPECT_EQ(first, second);
    }

}  // namespace
}  // namespace openmeta
