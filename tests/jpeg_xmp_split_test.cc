// SPDX-License-Identifier: Apache-2.0

#include "custom_xmp_test_fixture.h"

#include "openmeta/meta_store.h"
#include "openmeta/metadata_authoring.h"
#include "openmeta/xmp_dump.h"

#include "../src/openmeta/jpeg_xmp_guid_internal.h"
#include "../src/openmeta/jpeg_xmp_split_internal.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace openmeta {
namespace {

    static constexpr std::string_view kCustomNamespace
        = custom_xmp_test::kSchema;

    static std::string_view as_text(std::span<const std::byte> bytes) noexcept
    {
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

    static std::vector<std::byte>
    render_portable_xmp(const MetaStore& store, XmpPortableOptions options)
    {
        options.include_exif            = false;
        options.include_iptc            = false;
        options.include_existing_xmp    = true;
        options.limits.max_output_bytes = 1024U * 1024U;

        const XmpDumpResult measured = dump_xmp_portable(store, {}, options);
        EXPECT_EQ(measured.status, XmpDumpStatus::OutputTruncated);
        EXPECT_GT(measured.needed, 65502U);
        EXPECT_LE(measured.needed, 1024U * 1024U);
        if (measured.status != XmpDumpStatus::OutputTruncated
            || measured.needed <= 65502U || measured.needed > 1024U * 1024U) {
            return {};
        }

        std::vector<std::byte> output(static_cast<size_t>(measured.needed));
        const XmpDumpResult rendered = dump_xmp_portable(store, output,
                                                         options);
        EXPECT_EQ(rendered.status, XmpDumpStatus::Ok);
        EXPECT_EQ(rendered.written, measured.needed);
        if (rendered.status != XmpDumpStatus::Ok
            || rendered.written != measured.needed) {
            return {};
        }
        return output;
    }

    TEST(JpegXmpSplit, PartitionsGeneratedPortablePacketAtPropertyBoundaries)
    {
        std::string large_value;
        large_value.reserve(80000U);
        for (size_t i = 0U; i < 40000U; ++i)
            large_value.append("<&");

        std::vector<MetadataAuthoringEntry> entries
            = custom_xmp_test::initial_entries();
        entries.push_back(custom_xmp_test::text_entry(kCustomNamespace,
                                                      "SmallBefore",
                                                      "small-before"));
        entries.push_back(custom_xmp_test::text_entry(kCustomNamespace,
                                                      "LargeText",
                                                      large_value));
        entries.push_back(custom_xmp_test::text_entry(kCustomNamespace,
                                                      "SmallAfter",
                                                      "small-after"));

        MetaStore store;
        ASSERT_TRUE(create_metadata_store(entries, &store).ok());

        XmpPortableOptions options;
        options.existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        options.preferred_prefixes.push_back(
            { std::string(kCustomNamespace), "xmpNote" });
        const std::vector<std::byte> portable = render_portable_xmp(store,
                                                                    options);
        ASSERT_GT(portable.size(), 65502U);

        detail::JpegXmpPartition partition;
        const char* error = detail::partition_jpeg_xmp(portable, &partition);
        ASSERT_EQ(error, nullptr) << (error ? error : "");
        ASSERT_FALSE(partition.standard.empty());
        ASSERT_FALSE(partition.extended.empty());
        ASSERT_LE(partition.standard.size(), 65502U);
        EXPECT_EQ(partition.guid,
                  detail::jpeg_extended_xmp_guid(partition.extended));

        const std::string_view source   = as_text(portable);
        const std::string_view standard = as_text(partition.standard);
        const std::string_view extended = as_text(partition.extended);
        EXPECT_TRUE(standard.starts_with("<?xpacket begin=\""));
        EXPECT_EQ(standard.find("<?xml"), std::string_view::npos);
        EXPECT_NE(standard.find("</rdf:RDF>\n</x:xmpmeta>\n<?xpacket end="),
                  std::string_view::npos);
        EXPECT_TRUE(extended.starts_with("<x:xmpmeta"));
        EXPECT_TRUE(extended.ends_with("</x:xmpmeta>\n"));
        EXPECT_EQ(extended.find("xpacket"), std::string_view::npos);
        EXPECT_NE(standard.find("x:xmptk="), std::string_view::npos);
        EXPECT_EQ(extended.find("x:xmptk="), std::string_view::npos);

        const size_t source_before = source.find("small-before");
        const size_t source_large  = source.find("<xmpNote:LargeText>");
        const size_t source_after  = source.find("small-after");
        ASSERT_NE(source_before, std::string_view::npos);
        ASSERT_NE(source_large, std::string_view::npos);
        ASSERT_NE(source_after, std::string_view::npos);
        const size_t standard_before = standard.find("small-before");
        const size_t standard_after  = standard.find("small-after");
        ASSERT_NE(standard_before, std::string_view::npos);
        ASSERT_NE(standard_after, std::string_view::npos);
        if (source_before < source_after)
            EXPECT_LT(standard_before, standard_after);
        else
            EXPECT_GT(standard_before, standard_after);
        EXPECT_EQ(standard.find("<xmpNote:LargeText>"), std::string_view::npos);
        EXPECT_NE(extended.find("<xmpNote:LargeText>"), std::string_view::npos);
        EXPECT_NE(extended.find("&lt;&amp;"), std::string_view::npos);

        EXPECT_NE(standard.find("<xmpNote:Record"), std::string_view::npos);
        EXPECT_EQ(extended.find("<xmpNote:Record"), std::string_view::npos);
        EXPECT_NE(standard.find("<rdf:Bag>"), std::string_view::npos);
        EXPECT_NE(standard.find("<rdf:Alt>"), std::string_view::npos);
        EXPECT_NE(standard.find("xmlns:xmpNote=\""), std::string_view::npos);
        EXPECT_NE(extended.find("xmlns:xmpNote=\""), std::string_view::npos);
        EXPECT_NE(standard.find("<xmpNote:HasExtendedXMP xmlns:xmpNote=\""
                                "http://ns.adobe.com/xmp/note/\">"),
                  std::string_view::npos);
    }

    TEST(JpegXmpSplit, UsesCompactStandardPacketForLargeDeclarations)
    {
        std::vector<std::string> uris;
        std::vector<std::string> paths;
        std::vector<MetadataAuthoringEntry> entries;
        uris.reserve(24U);
        paths.reserve(24U);
        entries.reserve(24U);
        for (uint32_t i = 0U; i < 24U; ++i) {
            std::string uri = "https://example.invalid/";
            uri.append(3900U, 'a');
            uri.append(std::to_string(i));
            uris.push_back(std::move(uri));
            paths.push_back(std::string("Value") + std::to_string(i));
        }
        entries.push_back(custom_xmp_test::text_entry(
            "http://www.w3.org/1999/02/22-rdf-syntax-ns#", "About",
            "urn:large?a=one&b=two"));
        for (size_t i = 0U; i < uris.size(); ++i) {
            entries.push_back(
                custom_xmp_test::text_entry(uris[i], paths[i], "short"));
        }

        MetaStore store;
        ASSERT_TRUE(create_metadata_store(entries, &store).ok());
        XmpPortableOptions options;
        options.existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        const std::vector<std::byte> portable = render_portable_xmp(store,
                                                                    options);
        ASSERT_GT(portable.size(), 65502U);

        detail::JpegXmpPartition partition;
        const char* error = detail::partition_jpeg_xmp(portable, &partition);
        ASSERT_EQ(error, nullptr) << (error ? error : "");
        const std::string_view standard = as_text(partition.standard);
        const std::string_view extended = as_text(partition.extended);
        EXPECT_LE(partition.standard.size(), 65502U);
        EXPECT_NE(standard.find(
                      "  <rdf:RDF xmlns:rdf=\""
                      "http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"),
                  std::string_view::npos);
        constexpr std::string_view subject
            = "<rdf:Description rdf:about=\"urn:large?a=one&amp;b=two\">";
        EXPECT_NE(standard.find(subject), std::string_view::npos);
        EXPECT_NE(extended.find(subject), std::string_view::npos);
        EXPECT_EQ(standard.find("xmlns:omns"), std::string_view::npos);
        EXPECT_EQ(standard.find("<omns"), std::string_view::npos);
        EXPECT_NE(extended.find("xmlns:omns"), std::string_view::npos);
        for (uint32_t i = 0U; i < 24U; ++i) {
            EXPECT_NE(extended.find(std::string(":Value") + std::to_string(i)),
                      std::string_view::npos);
        }
    }

    TEST(JpegXmpSplit, RejectsMalformedPacketWithoutPublishingPartialData)
    {
        std::string large_value(66000U, 'v');
        std::vector<MetadataAuthoringEntry> entries;
        entries.push_back(custom_xmp_test::text_entry(kCustomNamespace,
                                                      "LargeText",
                                                      large_value));
        MetaStore store;
        ASSERT_TRUE(create_metadata_store(entries, &store).ok());
        XmpPortableOptions options;
        options.existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        const std::vector<std::byte> portable = render_portable_xmp(store,
                                                                    options);
        ASSERT_GT(portable.size(), 65502U);

        std::string malformed(as_text(portable));
        const size_t close = malformed.rfind("</x:xmpmeta>\n");
        ASSERT_NE(close, std::string::npos);
        malformed.replace(close, std::string_view("</x:xmpmeta>\n").size(),
                          "</x:xmpmeta\n");
        const std::span<const std::byte> malformed_bytes(
            reinterpret_cast<const std::byte*>(malformed.data()),
            malformed.size());

        detail::JpegXmpPartition output;
        output.standard = { std::byte { 0x41U }, std::byte { 0x42U } };
        output.extended = { std::byte { 0x53U } };
        output.guid.fill('F');
        const std::vector<std::byte> old_standard = output.standard;
        const std::vector<std::byte> old_extended = output.extended;
        const detail::JpegXmpGuid old_guid        = output.guid;

        const char* error = detail::partition_jpeg_xmp(malformed_bytes,
                                                       &output);
        EXPECT_NE(error, nullptr);
        EXPECT_EQ(output.standard, old_standard);
        EXPECT_EQ(output.extended, old_extended);
        EXPECT_EQ(output.guid, old_guid);

        // Even an otherwise empty compact standard packet must fit the subject.
        std::string oversized(as_text(portable));
        const std::string_view key = "rdf:about=\"";
        const auto about           = oversized.find(key);
        ASSERT_NE(about, std::string::npos);
        oversized.insert(about + key.size(), 65502U, 's');
        const auto bytes = std::as_bytes(std::span(oversized));
        EXPECT_NE(detail::partition_jpeg_xmp(bytes, &output), nullptr);
        EXPECT_EQ(output.standard, old_standard);
        EXPECT_EQ(output.extended, old_extended);
        EXPECT_EQ(output.guid, old_guid);
    }

}  // namespace
}  // namespace openmeta
