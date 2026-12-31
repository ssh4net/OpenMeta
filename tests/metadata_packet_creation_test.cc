// SPDX-License-Identifier: Apache-2.0

#include "metadata_container_test_fixture.h"
#include "openmeta/metadata_create_only.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <span>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    using Bytes = std::vector<std::byte>;

    static bool contains(const Bytes& bytes, std::string_view text)
    {
        const auto value = std::as_bytes(std::span(text));
        return std::search(bytes.begin(), bytes.end(), value.begin(),
                           value.end())
               != bytes.end();
    }

    TEST(MetadataPacketCreation, AddsExifAndPreservesExistingEntriesAndPixels)
    {
        const MetadataAssignment first[] = {
            { "IFD0:Artist", "L. Brown" }, { "ExifIFD:ExposureTime", "1/250" }
        };
        const MetadataAssignment second[] = { { "IFD0:Artist", "New artist" },
                                              { "IFD0:Copyright", "Studio" } };
        for (const Bytes& source : { container_test::make_png_fixture(),
                                     container_test::make_webp_fixture() }) {
            Bytes edited;
            auto made = create_missing_metadata(source, first, &edited);
            ASSERT_TRUE(made.ok())
                << metadata_create_only_status_name(made.status);
            EXPECT_EQ(made.created, 2U);
            const auto result = create_missing_metadata(edited, second,
                                                        &edited);
            ASSERT_TRUE(result.ok())
                << metadata_create_only_status_name(result.status);
            EXPECT_EQ(result.created, 1U);
            EXPECT_EQ(result.preserved, 1U);
            EXPECT_EQ(result.rejected, 0U);
            EXPECT_TRUE(contains(edited, "L. Brown"));
            EXPECT_FALSE(contains(edited, "New artist"));
            EXPECT_TRUE(contains(edited, "Studio"));
            EXPECT_TRUE(contains(edited, "keep"));
            if (source[0] == std::byte { 'R' }) {
                EXPECT_EQ(edited[20], std::byte { 0x28U });
                EXPECT_TRUE(contains(edited, "old"));
            }
            const Bytes before = edited;
            made = create_missing_metadata(edited, first, &edited);
            ASSERT_TRUE(made.ok());
            EXPECT_EQ(made.created, 0U);
            EXPECT_EQ(made.preserved, 2U);
            EXPECT_EQ(edited, before);
        }
    }

    TEST(MetadataPacketCreation, PngTextAndExifShareOneTransaction)
    {
        Bytes input                      = container_test::make_png_fixture();
        const MetadataAssignment mixed[] = { { "PNG:Title-fr", "Jardin" },
                                             { "IFD0:Artist", "A. Lee" },
                                             { "PNG:Comment", "changed" } };
        Bytes output;
        const auto made = create_missing_metadata(input, mixed, &output);
        ASSERT_TRUE(made.ok()) << metadata_create_only_status_name(made.status);
        EXPECT_EQ(made.created, 3U);
        EXPECT_EQ(made.preserved, 1U);
        EXPECT_TRUE(contains(output, "Jardin"));
        EXPECT_TRUE(contains(output, "A. Lee"));
        EXPECT_FALSE(contains(output, "changed"));
        ASSERT_GE(output.size(), input.size());
        EXPECT_TRUE(
            std::equal(input.begin() + 33, input.end(),
                       output.end()
                           - static_cast<std::ptrdiff_t>(input.size() - 33U)));
        const auto replay = create_missing_metadata(output, mixed, &input);
        ASSERT_TRUE(replay.ok());
        EXPECT_EQ(replay.created, 0U);
        EXPECT_EQ(replay.preserved, 4U);
        EXPECT_EQ(input, output);

        const MetadataAssignment extra[] = { { "ExifIFD:ISO", "200" },
                                             { "PNG:Comment", "overwrite" } };
        MetadataNamedOptions strict;
        strict.synchronize = true;
        const auto refused = create_missing_metadata(output, extra, &output,
                                                     strict);
        EXPECT_EQ(refused.status,
                  MetadataCreateOnlyStatus::IncompatibleMetadata);
        EXPECT_EQ(refused.created, 0U);
        EXPECT_EQ(input, output);
    }

    TEST(MetadataPacketCreation, RefusesUnsupportedFamiliesAndUnverifiedImages)
    {
        const MetadataAssignment fields[]
            = { { "IFD0:Artist", "A" }, { "IPTC:Headline", "Native IIM" } };
        const Bytes sentinel { std::byte { 0x42U } };
        Bytes output = sentinel;
        for (const Bytes& input : { container_test::make_png_fixture(),
                                    container_test::make_webp_fixture() }) {
            EXPECT_EQ(create_missing_metadata(input, fields, &output).status,
                      MetadataCreateOnlyStatus::IncompatibleMetadata);
            EXPECT_EQ(output, sentinel);
        }
        const auto exif = std::span(fields).first(1U);
        Bytes png       = container_test::make_png_fixture();
        png[32] ^= std::byte { 1U };
        EXPECT_FALSE(create_missing_metadata(png, exif, &output).ok());
        EXPECT_EQ(output, sentinel);
        Bytes webp = container_test::make_webp_fixture();
        webp[24]   = std::byte { 2U };
        EXPECT_FALSE(create_missing_metadata(webp, exif, &output).ok());
        EXPECT_EQ(output, sentinel);
        // A single lossless frame can supply a canvas for the new header.
        webp.resize(12U);
        container_test::append_webp_chunk(&webp, fourcc('V', 'P', '8', 'L'),
                                          container_test::kWebpVp8l);
        webp[4U] = static_cast<std::byte>(webp.size() - 8U);
        ASSERT_TRUE(create_missing_metadata(webp, exif, &output).ok());
        ASSERT_GE(output.size(), 30U);
        EXPECT_EQ(output[20], std::byte { 0x08 });
        EXPECT_TRUE(std::equal(webp.begin() + 12, webp.end(),
                               output.end() - (webp.size() - 12U)));
        output = sentinel;
        // Never infer a header for a multichunk layout.
        container_test::append_webp_chunk(&webp, fourcc('F', 'R', 'E', 'E'),
                                          container_test::kWebpFree);
        webp[4U] = static_cast<std::byte>(webp.size() - 8U);
        EXPECT_FALSE(create_missing_metadata(webp, exif, &output).ok());
        EXPECT_EQ(output, sentinel);
    }

    TEST(MetadataPacketCreation, PrefersXmpWhenIimIsUnavailable)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "XMP readback requires Expat";
#else
        MetadataNamedOptions sync;
        sync.preferred                    = true;
        sync.synchronize                  = true;
        const MetadataAssignment fields[] = { { "Artist", "Lee" },
                                              { "Keywords", "garden" },
                                              { "Keywords", "flower" },
                                              { "Headline", "Morning" },
                                              { "ObjectName", "Rose" } };
        for (const Bytes& source : { container_test::make_png_fixture(),
                                     container_test::make_webp_fixture() }) {
            Bytes out;
            const auto result = create_missing_metadata(source, fields, &out,
                                                        sync);
            ASSERT_TRUE(result.ok())
                << metadata_create_only_status_name(result.status);
            EXPECT_EQ(result.created, 7U);
            if (source[0] == std::byte { 'R' }) {
                EXPECT_EQ(out[20U], std::byte { 0x2CU });
            }
            EXPECT_TRUE(contains(out, "dc:subject"));
            EXPECT_TRUE(contains(out, "dc:title"));
            EXPECT_TRUE(contains(out, "photoshop:Headline"));
            EXPECT_FALSE(contains(out, "Photoshop 3.0"));
            Bytes preserved;
            const auto kept = create_missing_metadata(out, fields, &preserved,
                                                      sync);
            ASSERT_TRUE(kept.ok());
            EXPECT_EQ(kept.preserved, 7U);
            EXPECT_EQ(kept.created, 0U);
            EXPECT_EQ(preserved, out);
            const MetadataAssignment conflict[] = { { "Keywords", "garden" },
                                                    { "IFD0:Make", "New" } };
            EXPECT_EQ(
                create_missing_metadata(out, conflict, &preserved, sync).status,
                MetadataCreateOnlyStatus::IncompatibleMetadata);
            EXPECT_EQ(preserved, out);
        }
#endif
    }

}  // namespace
}  // namespace openmeta
