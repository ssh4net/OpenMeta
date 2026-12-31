// SPDX-License-Identifier: Apache-2.0

#include "openmeta/metadata_create_only.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

namespace openmeta {
namespace {

    using Bytes = std::vector<std::byte>;

    static bool contains_text(std::span<const std::byte> bytes,
                              std::string_view text) noexcept
    {
        const std::span<const std::byte> needle = std::as_bytes(
            std::span(text.data(), text.size()));
        return std::search(bytes.begin(), bytes.end(), needle.begin(),
                           needle.end())
               != bytes.end();
    }

    TEST(MetadataExv, EmitsMixedDetachedMetadata)
    {
        const std::array<MetadataAssignment, 4U> fields = { {
            { "IFD0:Artist", "J. Lam" },
            { "IPTC:Keywords", "lake" },
            { "XMP-dc:Title", "EXV title" },
            { "JPEG:Comment", "Print" },
        } };
        Bytes output;
        const MetadataCreateOnlyResult created = create_metadata_exv(fields,
                                                                     &output);
        ASSERT_TRUE(created.ok())
            << metadata_create_only_status_name(created.status);

        constexpr std::array<std::byte, 7U> signature = {
            std::byte { 0xFFU }, std::byte { 0x01U }, std::byte { 'E' },
            std::byte { 'x' },   std::byte { 'i' },   std::byte { 'v' },
            std::byte { '2' },
        };
        constexpr std::array<std::byte, 2U> eoi = {
            std::byte { 0xFFU },
            std::byte { 0xD9U },
        };
        ASSERT_GE(output.size(), signature.size() + eoi.size());
        EXPECT_TRUE(
            std::equal(signature.begin(), signature.end(), output.begin()));
        EXPECT_TRUE(std::equal(eoi.begin(), eoi.end(), output.end() - 2));
        EXPECT_TRUE(contains_text(output, std::string_view("Exif\0\0", 6U)));
        EXPECT_TRUE(contains_text(output, "J. Lam"));
        EXPECT_TRUE(contains_text(output, "http://ns.adobe.com/xap/1.0/"));
        EXPECT_TRUE(contains_text(output, "EXV title"));
        EXPECT_TRUE(contains_text(output, "Photoshop 3.0"));
        EXPECT_TRUE(contains_text(output, "Print"));
        constexpr std::array<std::byte, 9U> iim = {
            std::byte { 0x1CU }, std::byte { 0x02U }, std::byte { 0x19U },
            std::byte { 0x00U }, std::byte { 0x04U }, std::byte { 'l' },
            std::byte { 'a' },   std::byte { 'k' },   std::byte { 'e' },
        };
        EXPECT_NE(std::search(output.begin(), output.end(), iim.begin(),
                              iim.end()),
                  output.end());

        Bytes repeated;
        ASSERT_TRUE(create_metadata_exv(fields, &repeated).ok());
        EXPECT_EQ(output, repeated);
    }

    TEST(MetadataExv, HonorsCustomXmpNamespaceAndPrefixOptions)
    {
        const MetadataAssignment fields[] = {
            { "XMP-lab:Status", "Ready" },
        };
        const std::array<XmpNamespacePrefix, 1U> namespaces      = { {
            { "urn:example:lab", "lab" },
        } };
        const std::array<MetadataNamedXmpField, 1U> declarations = { {
            { "XMP-lab:Status", XmpContainerKind::None },
        } };
        MetadataNamedOptions options;
        options.preferred      = true;
        options.xmp_namespaces = namespaces;
        options.xmp_fields     = declarations;

        Bytes output;
        const MetadataCreateOnlyResult created
            = create_metadata_exv(fields, &output, options);
        ASSERT_TRUE(created.ok())
            << metadata_create_only_status_name(created.status) << ": "
            << static_cast<unsigned int>(created.transfer_status);
        EXPECT_TRUE(contains_text(output, "urn:example:lab"));
        EXPECT_TRUE(contains_text(output, "lab:Status"));
        EXPECT_TRUE(contains_text(output, "Ready"));
    }

    TEST(MetadataExv, SynchronizesAuthorAndAcceptsOrientationAlone)
    {
        const MetadataAssignment author[] = { { "IFD0:Artist", "Pat" } };
        MetadataNamedOptions options;
        options.synchronize = true;
        Bytes output;
        ASSERT_TRUE(create_metadata_exv(author, &output, options).ok());
        EXPECT_TRUE(contains_text(output, "dc:creator"));
        EXPECT_TRUE(contains_text(output, "Pat"));

        const MetadataAssignment orientation[] = {
            { "IFD0:Orientation", "6" },
        };
        const MetadataCreateOnlyResult oriented
            = create_metadata_exv(orientation, &output);
        ASSERT_TRUE(oriented.ok())
            << metadata_create_only_status_name(oriented.status) << ": "
            << static_cast<unsigned int>(oriented.transfer_status);
        EXPECT_TRUE(contains_text(output, std::string_view("Exif\0\0", 6U)));
    }

    TEST(MetadataExv, PreservesRelativeIptcImageRegion)
    {
        const std::array<MetadataAssignment, 6U> region = { {
            { "XMP-iptcExt:ImageRegion[1]/RegionBoundary/rbShape", "rectangle" },
            { "XMP-iptcExt:ImageRegion[1]/RegionBoundary/rbUnit", "relative" },
            { "XMP-iptcExt:ImageRegion[1]/RegionBoundary/rbX", "0.1" },
            { "XMP-iptcExt:ImageRegion[1]/RegionBoundary/rbY", "0.2" },
            { "XMP-iptcExt:ImageRegion[1]/RegionBoundary/rbW", "0.5" },
            { "XMP-iptcExt:ImageRegion[1]/RegionBoundary/rbH", "0.5" },
        } };
        Bytes output;
        const MetadataCreateOnlyResult created = create_metadata_exv(region,
                                                                     &output);
        ASSERT_TRUE(created.ok())
            << metadata_create_only_status_name(created.status) << ": "
            << static_cast<unsigned int>(created.transfer_status);
        EXPECT_TRUE(contains_text(output, "ImageRegion"));
        EXPECT_TRUE(contains_text(output, "rectangle"));
        EXPECT_TRUE(contains_text(output, "0.5"));
    }

    TEST(MetadataExv, MeasuresExtendedXmpAndJpegCommentWidth)
    {
        const std::string long_title(120000U, 'x');
        const MetadataAssignment xmp[] = { { "XMP-dc:Title", long_title } };
        Bytes output;
        const MetadataCreateOnlyResult extended = create_metadata_exv(xmp,
                                                                      &output);
        ASSERT_TRUE(extended.ok())
            << metadata_create_only_status_name(extended.status) << ": "
            << static_cast<unsigned int>(extended.transfer_status);
        EXPECT_TRUE(
            contains_text(output, "http://ns.adobe.com/xmp/extension/"));
        EXPECT_GE(std::count(output.begin(), output.end(), std::byte { 'x' }),
                  long_title.size());

        const std::string maximum_comment(kMetadataJpegCommentMaxBytes, 'c');
        const MetadataAssignment maximum[] = {
            { "JPEG:Comment", maximum_comment },
        };
        Bytes maximum_output;
        ASSERT_TRUE(create_metadata_exv(maximum, &maximum_output).ok());
        EXPECT_EQ(maximum_output.size(), kMetadataJpegCommentMaxBytes + 13U);

        const std::string too_wide(kMetadataJpegCommentMaxBytes + 1U, 'c');
        const MetadataAssignment oversized[] = {
            { "JPEG:Comment", too_wide },
        };
        const Bytes before { std::byte { 0x55U } };
        Bytes unchanged = before;
        EXPECT_FALSE(create_metadata_exv(oversized, &unchanged).ok());
        EXPECT_EQ(unchanged, before);
    }

    TEST(MetadataExv, RejectsEmptyAndLateFailuresWithoutChangingOutput)
    {
        EXPECT_EQ(create_metadata_exv({}, nullptr).status,
                  MetadataCreateOnlyStatus::NullOutput);
        const Bytes before { std::byte { 0x55U } };
        Bytes unchanged = before;
        EXPECT_EQ(create_metadata_exv({}, &unchanged).status,
                  MetadataCreateOnlyStatus::IncompatibleMetadata);
        EXPECT_EQ(unchanged, before);
        const MetadataAssignment unsupported[] = {
            { "PNG:Title", "raster" },
        };
        EXPECT_EQ(create_metadata_exv(unsupported, &unchanged).status,
                  MetadataCreateOnlyStatus::IncompatibleMetadata);
        EXPECT_EQ(unchanged, before);

        const std::string too_large_for_app1(70000U, 'a');
        const MetadataAssignment fields[] = {
            { "IFD0:Artist", too_large_for_app1 },
        };
        const MetadataCreateOnlyResult failed = create_metadata_exv(fields,
                                                                    &unchanged);
        EXPECT_EQ(failed.status, MetadataCreateOnlyStatus::PreparationFailed);
        EXPECT_EQ(failed.transfer_status, TransferStatus::LimitExceeded);
        EXPECT_EQ(unchanged, before);

        Bytes aliased {
            std::byte { 'a' }, std::byte { 'l' }, std::byte { 'i' },
            std::byte { 'a' }, std::byte { 's' },
        };
        const std::string_view value(reinterpret_cast<const char*>(
                                         aliased.data()),
                                     aliased.size());
        const MetadataAssignment alias_field[] = {
            { "JPEG:Comment", value },
        };
        ASSERT_TRUE(create_metadata_exv(alias_field, &aliased).ok());
        EXPECT_TRUE(contains_text(aliased, "alias"));
    }

}  // namespace
}  // namespace openmeta
