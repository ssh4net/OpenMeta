// SPDX-License-Identifier: Apache-2.0

#include "metadata_container_test_fixture.h"
#include "openmeta/metadata_create_only.h"
#include "openmeta/metadata_named_editing.h"
#include "openmeta/simple_meta.h"

#include "../src/openmeta/jpeg_xmp_guid_internal.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace openmeta {
#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
namespace {

    static void append_bytes(std::string_view text, std::vector<std::byte>* out)
    {
        for (const char value : text) {
            out->push_back(std::byte { static_cast<uint8_t>(value) });
        }
    }


    static void append_u16be(uint16_t value, std::vector<std::byte>* out)
    {
        out->push_back(
            std::byte { static_cast<uint8_t>((value >> 8U) & 0xFFU) });
        out->push_back(std::byte { static_cast<uint8_t>(value & 0xFFU) });
    }


    static void append_u32be(uint32_t value, std::vector<std::byte>* out)
    {
        out->push_back(
            std::byte { static_cast<uint8_t>((value >> 24U) & 0xFFU) });
        out->push_back(
            std::byte { static_cast<uint8_t>((value >> 16U) & 0xFFU) });
        out->push_back(
            std::byte { static_cast<uint8_t>((value >> 8U) & 0xFFU) });
        out->push_back(std::byte { static_cast<uint8_t>(value & 0xFFU) });
    }


    static void append_jpeg_segment(std::span<const std::byte> payload,
                                    std::vector<std::byte>* jpeg)
    {
        jpeg->push_back(std::byte { 0xFF });
        jpeg->push_back(std::byte { 0xE1 });
        append_u16be(static_cast<uint16_t>(payload.size() + 2U), jpeg);
        jpeg->insert(jpeg->end(), payload.begin(), payload.end());
    }


    static std::string make_main_packet(std::string_view guid,
                                        bool link_as_element,
                                        bool include_toolkit = false)
    {
        std::string packet = "<x:xmpmeta xmlns:x='adobe:ns:meta/'";
        if (include_toolkit) {
            packet.append(" x:xmptk='Adobe XMP Core 6.0'");
        }
        packet.append(
            "><rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
            "<rdf:Description xmlns:assoc='http://ns.adobe.com/xmp/note/' "
            "xmlns:m='urn:example:main'");
        if (!link_as_element) {
            packet.append(" assoc:HasExtendedXMP='");
            packet.append(guid);
            packet.push_back('\'');
        }
        packet.push_back('>');
        if (link_as_element) {
            packet.append("<assoc:HasExtendedXMP>");
            packet.append(guid);
            packet.append("</assoc:HasExtendedXMP>");
        }
        packet.append("<m:Main>main-value</m:Main>"
                      "</rdf:Description></rdf:RDF></x:xmpmeta>");
        return packet;
    }


    static std::string lowercase_hex(std::string_view value)
    {
        std::string lowered;
        lowered.reserve(value.size());
        for (const char character : value) {
            lowered.push_back(character >= 'A' && character <= 'F'
                                  ? static_cast<char>(character - 'A' + 'a')
                                  : character);
        }
        return lowered;
    }


    static std::string make_extended_packet(std::string_view schema,
                                            std::string_view property,
                                            std::string_view value,
                                            bool include_toolkit = false)
    {
        std::string packet = "<x:xmpmeta xmlns:x='adobe:ns:meta/'";
        if (include_toolkit) {
            packet.append(" x:xmptk='Adobe XMP Core 6.0'");
        }
        packet.append(
            "><rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
            "<rdf:Description xmlns:ex='");
        packet.append(schema);
        packet.append("'><ex:");
        packet.append(property);
        packet.push_back('>');
        packet.append(value);
        packet.append("</ex:");
        packet.append(property);
        packet.append("></rdf:Description></rdf:RDF></x:xmpmeta>");
        return packet;
    }


    static void append_extended_chunk_bytes(std::vector<std::byte>* jpeg,
                                            std::string_view guid,
                                            uint32_t full_length,
                                            uint32_t offset,
                                            std::string_view bytes)
    {
        static constexpr char kExtensionSignature[]
            = "http://ns.adobe.com/xmp/extension/\0";
        std::vector<std::byte> payload;
        append_bytes(std::string_view(kExtensionSignature,
                                      sizeof(kExtensionSignature) - 1U),
                     &payload);
        append_bytes(guid, &payload);
        append_u32be(full_length, &payload);
        append_u32be(offset, &payload);
        append_bytes(bytes, &payload);
        append_jpeg_segment(payload, jpeg);
    }


    static void append_extended_chunk(std::vector<std::byte>* jpeg,
                                      std::string_view guid,
                                      std::string_view packet, size_t offset,
                                      size_t size)
    {
        append_extended_chunk_bytes(jpeg, guid,
                                    static_cast<uint32_t>(packet.size()),
                                    static_cast<uint32_t>(offset),
                                    packet.substr(offset, size));
    }


    static std::vector<std::byte>
    make_jpeg(std::string_view main_packet, std::string_view guid,
              std::string_view linked_packet, std::string_view unrelated_guid,
              std::string_view unrelated_packet, bool omit_linked_second_half,
              bool duplicate_linked_first_half,
              std::string_view second_main_packet = {},
              bool add_inconsistent_linked_chunk  = false)
    {
        static constexpr char kMainSignature[]
            = "http://ns.adobe.com/xap/1.0/\0";
        std::vector<std::byte> jpeg { std::byte { 0xFF }, std::byte { 0xD8 } };
        std::vector<std::byte> main_payload;
        append_bytes(std::string_view(kMainSignature,
                                      sizeof(kMainSignature) - 1U),
                     &main_payload);
        append_bytes(main_packet, &main_payload);
        append_jpeg_segment(main_payload, &jpeg);
        if (!second_main_packet.empty()) {
            main_payload.clear();
            append_bytes(std::string_view(kMainSignature,
                                          sizeof(kMainSignature) - 1U),
                         &main_payload);
            append_bytes(second_main_packet, &main_payload);
            append_jpeg_segment(main_payload, &jpeg);
        }

        const size_t linked_split    = linked_packet.size() / 2U;
        const size_t unrelated_split = unrelated_packet.size() / 2U;
        if (!linked_packet.empty()) {
            if (!omit_linked_second_half) {
                append_extended_chunk(&jpeg, guid, linked_packet, linked_split,
                                      linked_packet.size() - linked_split);
            }
        }
        if (!unrelated_packet.empty()) {
            append_extended_chunk(&jpeg, unrelated_guid, unrelated_packet, 0U,
                                  unrelated_split);
        }
        if (!linked_packet.empty()) {
            append_extended_chunk(&jpeg, guid, linked_packet, 0U, linked_split);
        }
        if (duplicate_linked_first_half && !linked_packet.empty()) {
            append_extended_chunk(&jpeg, guid, linked_packet, 0U, linked_split);
        }
        if (!unrelated_packet.empty()) {
            append_extended_chunk(&jpeg, unrelated_guid, unrelated_packet,
                                  unrelated_split,
                                  unrelated_packet.size() - unrelated_split);
        }
        if (add_inconsistent_linked_chunk && !linked_packet.empty()) {
            append_extended_chunk_bytes(
                &jpeg, guid, static_cast<uint32_t>(linked_packet.size() + 1U),
                static_cast<uint32_t>(linked_packet.size()), "X");
        }
        jpeg.push_back(std::byte { 0xFF });
        jpeg.push_back(std::byte { 0xD9 });
        return jpeg;
    }


    static SimpleMetaResult read_jpeg(std::span<const std::byte> bytes,
                                      MetaStore* store,
                                      const SimpleMetaDecodeOptions& options
                                      = SimpleMetaDecodeOptions {})
    {
        std::array<ContainerBlockRef, 32> blocks {};
        std::array<ExifIfdRef, 32> ifds {};
        std::array<std::byte, 4096> payload {};
        std::array<uint32_t, 32> payload_indices {};
        return simple_meta_read(bytes, *store, blocks, ifds, payload,
                                payload_indices, options);
    }


    static bool has_xmp_value(const MetaStore& store, std::string_view schema,
                              std::string_view path, std::string_view value)
    {
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::XmpProperty) {
                continue;
            }
            const std::string_view entry_schema(
                reinterpret_cast<const char*>(
                    store.arena()
                        .span(entry.key.data.xmp_property.schema_ns)
                        .data()),
                entry.key.data.xmp_property.schema_ns.size);
            const std::string_view entry_path(
                reinterpret_cast<const char*>(
                    store.arena()
                        .span(entry.key.data.xmp_property.property_path)
                        .data()),
                entry.key.data.xmp_property.property_path.size);
            if (entry_schema != schema || entry_path != path
                || entry.value.kind != MetaValueKind::Text) {
                continue;
            }
            const std::span<const std::byte> bytes = store.arena().span(
                entry.value.data.span);
            if (std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                 bytes.size())
                == value) {
                return true;
            }
        }
        return false;
    }


    static size_t count_xmp_path(const MetaStore& store,
                                 std::string_view schema, std::string_view path)
    {
        size_t count = 0U;
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::XmpProperty) {
                continue;
            }
            const std::string_view entry_schema(
                reinterpret_cast<const char*>(
                    store.arena()
                        .span(entry.key.data.xmp_property.schema_ns)
                        .data()),
                entry.key.data.xmp_property.schema_ns.size);
            const std::string_view entry_path(
                reinterpret_cast<const char*>(
                    store.arena()
                        .span(entry.key.data.xmp_property.property_path)
                        .data()),
                entry.key.data.xmp_property.property_path.size);
            if (entry_schema == schema && entry_path == path) {
                ++count;
            }
        }
        return count;
    }


    static std::string make_named_main_packet(std::string_view guid,
                                              std::string_view property,
                                              std::string_view value,
                                              bool include_link = true)
    {
        std::string packet
            = "<x:xmpmeta xmlns:x='adobe:ns:meta/'>"
              "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
              "<rdf:Description xmlns:lab='urn:example:lab'";
        if (include_link) {
            packet.append(" xmlns:assoc='http://ns.adobe.com/xmp/note/' "
                          "assoc:HasExtendedXMP='");
            packet.append(guid);
            packet.push_back('\'');
        }
        packet.append("><lab:");
        packet.append(property);
        packet.push_back('>');
        packet.append(value);
        packet.append("</lab:");
        packet.append(property);
        packet.append("></rdf:Description></rdf:RDF></x:xmpmeta>");
        return packet;
    }


    static std::string packet_guid(std::string_view packet)
    {
        const auto digest = detail::jpeg_extended_xmp_guid(
            std::as_bytes(std::span(packet)));
        return std::string(digest.begin(), digest.end());
    }


    static std::vector<std::byte>
    make_editable_jpeg(std::string_view main_packet, std::string_view guid,
                       std::string_view linked_packet,
                       std::string_view unrelated_guid     = {},
                       std::string_view unrelated_packet   = {},
                       bool omit_linked_second_half        = false,
                       bool duplicate_linked_first_half    = false,
                       std::string_view second_main_packet = {},
                       bool add_inconsistent_linked_chunk  = false)
    {
        std::vector<std::byte> jpeg
            = make_jpeg(main_packet, guid, linked_packet, unrelated_guid,
                        unrelated_packet, omit_linked_second_half,
                        duplicate_linked_first_half, second_main_packet,
                        add_inconsistent_linked_chunk);
        jpeg.resize(jpeg.size() - 2U);
        const container_test::JpegFixture scan
            = container_test::make_jpeg_fixture();
        jpeg.insert(jpeg.end(),
                    scan.bytes.begin()
                        + static_cast<std::ptrdiff_t>(scan.scan_offset),
                    scan.bytes.end());
        return jpeg;
    }


    static MetadataNamedOptions named_xmp_options()
    {
        static const XmpNamespacePrefix kNamespaces[] = {
            { "urn:example:lab", "lab" },
        };
        static constexpr MetadataNamedXmpField kFields[] = {
            { "XMP-lab:Standard" },
            { "XMP-lab:Added" },
            { "XMP-lab:Extended" },
            { "XMP-lab:Shared" },
        };
        MetadataNamedOptions options;
        options.xmp_namespaces = kNamespaces;
        options.xmp_fields     = kFields;
        return options;
    }


    static void
    expect_named_create_refused(std::span<const std::byte> jpeg,
                                std::span<const MetadataAssignment> fields,
                                const MetadataNamedOptions& options)
    {
        const std::vector<std::byte> sentinel { std::byte { 0x41U },
                                                std::byte { 0x42U } };
        std::vector<std::byte> output = sentinel;
        const MetadataCreateOnlyResult result
            = create_missing_metadata(jpeg, fields, &output, options);
        EXPECT_FALSE(result.ok())
            << metadata_create_only_status_name(result.status);
        EXPECT_EQ(output, sentinel);
    }
}  // namespace

TEST(JpegExtendedXmpRead, AssociatesInterleavedChunksByFullGuid)
{
    const std::string extended = make_extended_packet("urn:example:extended",
                                                      "Detail",
                                                      "extended-value");
    const std::string unrelated
        = make_extended_packet("urn:example:orphan", "Secret", "orphan-value");
    constexpr std::string_view kGuid = "17BAFD01530F4974C501B02B1D2D060A";
    constexpr std::string_view kUnrelatedGuid
        = "7FCE20B858A88C400F4D9E5521D12EAB";
    ASSERT_EQ(extended,
              "<x:xmpmeta xmlns:x='adobe:ns:meta/'>"
              "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
              "<rdf:Description xmlns:ex='urn:example:extended'>"
              "<ex:Detail>extended-value</ex:Detail>"
              "</rdf:Description></rdf:RDF></x:xmpmeta>");

    const detail::JpegXmpGuid expected_guid {
        '1', '7', 'B', 'A', 'F', 'D', '0', '1', '5', '3', '0',
        'F', '4', '9', '7', '4', 'C', '5', '0', '1', 'B', '0',
        '2', 'B', '1', 'D', '2', 'D', '0', '6', '0', 'A',
    };
    EXPECT_EQ(detail::jpeg_extended_xmp_guid(std::as_bytes(std::span(extended))),
              expected_guid);

    const std::string main            = make_main_packet(kGuid, false);
    const std::vector<std::byte> jpeg = make_jpeg(main, kGuid, extended,
                                                  kUnrelatedGuid, unrelated,
                                                  false, false);
    MetaStore store;
    const SimpleMetaResult read = read_jpeg(jpeg, &store);

    ASSERT_EQ(read.xmp.status, XmpDecodeStatus::Ok);
    EXPECT_EQ(read.xmp.entries_decoded, 2U);
    EXPECT_TRUE(has_xmp_value(store, "urn:example:main", "Main", "main-value"));
    EXPECT_TRUE(has_xmp_value(store, "urn:example:extended", "Detail",
                              "extended-value"));
    EXPECT_FALSE(has_xmp_value(store, "http://ns.adobe.com/xmp/note/",
                               "HasExtendedXMP", kGuid));
    EXPECT_FALSE(
        has_xmp_value(store, "urn:example:orphan", "Secret", "orphan-value"));
}


TEST(JpegExtendedXmpRead, TextLinkAndIncompleteOrphanKeepMainMetadataOnly)
{
    const std::string extended = make_extended_packet("urn:example:extended",
                                                      "Detail",
                                                      "extended-value");
    const std::string unrelated
        = make_extended_packet("urn:example:orphan", "Secret", "orphan-value");
    constexpr std::string_view kGuid = "17BAFD01530F4974C501B02B1D2D060A";
    constexpr std::string_view kUnrelatedGuid
        = "7FCE20B858A88C400F4D9E5521D12EAB";
    const std::string main            = make_main_packet(kGuid, true);
    const std::vector<std::byte> jpeg = make_jpeg(main, kGuid, extended,
                                                  kUnrelatedGuid, unrelated,
                                                  true, false);
    MetaStore store;
    const SimpleMetaResult read = read_jpeg(jpeg, &store);

    EXPECT_EQ(read.xmp.status, XmpDecodeStatus::Malformed);
    EXPECT_TRUE(has_xmp_value(store, "urn:example:main", "Main", "main-value"));
    EXPECT_FALSE(has_xmp_value(store, "urn:example:extended", "Detail",
                               "extended-value"));
    EXPECT_FALSE(has_xmp_value(store, "http://ns.adobe.com/xmp/note/",
                               "HasExtendedXMP", kGuid));
    EXPECT_FALSE(
        has_xmp_value(store, "urn:example:orphan", "Secret", "orphan-value"));
}


TEST(JpegExtendedXmpRead, LowercaseLinkAndPhysicalGuidMatchDigest)
{
    const std::string extended = make_extended_packet("urn:example:extended",
                                                      "Detail",
                                                      "extended-value");
    constexpr std::string_view kGuid  = "17BAFD01530F4974C501B02B1D2D060A";
    const std::string lowercase       = lowercase_hex(kGuid);
    const std::string main            = make_main_packet(lowercase, false);
    const std::vector<std::byte> jpeg = make_jpeg(main, lowercase, extended, {},
                                                  {}, false, false);
    MetaStore store;
    const SimpleMetaResult read = read_jpeg(jpeg, &store);

    ASSERT_EQ(read.xmp.status, XmpDecodeStatus::Ok);
    EXPECT_EQ(read.xmp.entries_decoded, 2U);
    EXPECT_TRUE(has_xmp_value(store, "urn:example:main", "Main", "main-value"));
    EXPECT_TRUE(has_xmp_value(store, "urn:example:extended", "Detail",
                              "extended-value"));
    EXPECT_FALSE(has_xmp_value(store, "http://ns.adobe.com/xmp/note/",
                               "HasExtendedXMP", lowercase));
}


TEST(JpegExtendedXmpRead, DuplicateXmpToolkitAcrossPacketsIsEnvelopeDetail)
{
    const std::string extended = make_extended_packet("urn:example:extended",
                                                      "Detail",
                                                      "extended-value", true);
    const detail::JpegXmpGuid digest = detail::jpeg_extended_xmp_guid(
        std::as_bytes(std::span(extended)));
    const std::string guid(digest.begin(), digest.end());
    const std::string main            = make_main_packet(guid, false, true);
    const std::vector<std::byte> jpeg = make_jpeg(main, guid, extended, {}, {},
                                                  false, false);
    MetaStore store;
    const SimpleMetaResult read = read_jpeg(jpeg, &store);

    ASSERT_EQ(read.xmp.status, XmpDecodeStatus::Ok);
    EXPECT_EQ(count_xmp_path(store, "adobe:ns:meta/", "XMPToolkit"), 1U);
    EXPECT_TRUE(has_xmp_value(store, "adobe:ns:meta/", "XMPToolkit",
                              "Adobe XMP Core 6.0"));
    EXPECT_TRUE(has_xmp_value(store, "urn:example:extended", "Detail",
                              "extended-value"));
}


TEST(JpegExtendedXmpRead, DuplicateOffsetsDoNotPublishExtensionValues)
{
    const std::string extended = make_extended_packet("urn:example:extended",
                                                      "Detail",
                                                      "extended-value");
    const std::string unrelated
        = make_extended_packet("urn:example:orphan", "Secret", "orphan-value");
    constexpr std::string_view kGuid = "17BAFD01530F4974C501B02B1D2D060A";
    constexpr std::string_view kUnrelatedGuid
        = "7FCE20B858A88C400F4D9E5521D12EAB";
    const std::string main            = make_main_packet(kGuid, false);
    const std::vector<std::byte> jpeg = make_jpeg(main, kGuid, extended,
                                                  kUnrelatedGuid, unrelated,
                                                  true, true);
    MetaStore store;
    const SimpleMetaResult read = read_jpeg(jpeg, &store);

    EXPECT_EQ(read.xmp.status, XmpDecodeStatus::Malformed);
    EXPECT_TRUE(has_xmp_value(store, "urn:example:main", "Main", "main-value"));
    EXPECT_FALSE(has_xmp_value(store, "urn:example:extended", "Detail",
                               "extended-value"));
}


TEST(JpegExtendedXmpRead, ConflictingLinksAcrossMainPacketsAreRejected)
{
    constexpr std::string_view kFirstGuid  = "17BAFD01530F4974C501B02B1D2D060A";
    constexpr std::string_view kSecondGuid = "7FCE20B858A88C400F4D9E5521D12EAB";
    const std::string first           = make_main_packet(kFirstGuid, false);
    const std::string second          = make_main_packet(kSecondGuid, false);
    const std::vector<std::byte> jpeg = make_jpeg(first, kFirstGuid, {}, {}, {},
                                                  false, false, second);
    MetaStore store;
    const SimpleMetaResult read = read_jpeg(jpeg, &store);

    EXPECT_EQ(read.xmp.status, XmpDecodeStatus::Malformed);
    EXPECT_EQ(read.xmp.entries_decoded, 2U);
    EXPECT_TRUE(has_xmp_value(store, "urn:example:main", "Main", "main-value"));
    EXPECT_FALSE(has_xmp_value(store, "http://ns.adobe.com/xmp/note/",
                               "HasExtendedXMP", kFirstGuid));
    EXPECT_FALSE(has_xmp_value(store, "http://ns.adobe.com/xmp/note/",
                               "HasExtendedXMP", kSecondGuid));
}


TEST(JpegExtendedXmpRead, InconsistentSameGuidLengthRejectsCompleteGroup)
{
    const std::string extended = make_extended_packet("urn:example:extended",
                                                      "Detail",
                                                      "extended-value");
    constexpr std::string_view kGuid  = "17BAFD01530F4974C501B02B1D2D060A";
    const std::string main            = make_main_packet(kGuid, false);
    const std::vector<std::byte> jpeg = make_jpeg(main, kGuid, extended, {}, {},
                                                  false, false, {}, true);
    MetaStore store;
    const SimpleMetaResult read = read_jpeg(jpeg, &store);

    EXPECT_EQ(read.xmp.status, XmpDecodeStatus::Malformed);
    EXPECT_EQ(read.xmp.entries_decoded, 1U);
    EXPECT_TRUE(has_xmp_value(store, "urn:example:main", "Main", "main-value"));
    EXPECT_FALSE(has_xmp_value(store, "urn:example:extended", "Detail",
                               "extended-value"));
}


TEST(JpegExtendedXmpRead, MalformedLinkedXmlPublishesNoExtensionEntries)
{
    const std::string malformed
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/'>"
          "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
          "<rdf:Description xmlns:ex='urn:example:extended'>"
          "<ex:Detail>broken</ex:WrongDetail>"
          "</rdf:Description></rdf:RDF></x:xmpmeta>";
    const detail::JpegXmpGuid digest = detail::jpeg_extended_xmp_guid(
        std::as_bytes(std::span(malformed)));
    const std::string guid(digest.begin(), digest.end());
    const std::string main            = make_main_packet(guid, false);
    const std::vector<std::byte> jpeg = make_jpeg(main, guid, malformed, {}, {},
                                                  false, false);
    MetaStore store;
    const SimpleMetaResult read = read_jpeg(jpeg, &store);

    EXPECT_EQ(read.xmp.status, XmpDecodeStatus::Malformed);
    EXPECT_EQ(read.xmp.entries_decoded, 1U);
    EXPECT_TRUE(has_xmp_value(store, "urn:example:main", "Main", "main-value"));
    EXPECT_FALSE(
        has_xmp_value(store, "urn:example:extended", "Detail", "broken"));
}


TEST(JpegExtendedXmpRead, ResourceBudgetFailurePublishesNoExtensionEntries)
{
    const std::string extended = make_extended_packet("urn:example:extended",
                                                      "Detail",
                                                      "extended-value");
    constexpr std::string_view kGuid  = "17BAFD01530F4974C501B02B1D2D060A";
    const std::string main            = make_main_packet(kGuid, false);
    const std::vector<std::byte> jpeg = make_jpeg(main, kGuid, extended, {}, {},
                                                  false, false);
    SimpleMetaDecodeOptions options;
    options.max_total_entries = 1U;
    MetaStore store;
    const SimpleMetaResult read = read_jpeg(jpeg, &store, options);

    EXPECT_EQ(read.xmp.status, XmpDecodeStatus::LimitExceeded);
    EXPECT_EQ(read.xmp.entries_decoded, 1U);
    EXPECT_TRUE(has_xmp_value(store, "urn:example:main", "Main", "main-value"));
    EXPECT_FALSE(has_xmp_value(store, "urn:example:extended", "Detail",
                               "extended-value"));
}


TEST(JpegExtendedXmpNamedEditing, CreatesReplaysReplacesAndRemovesAcrossPackets)
{
    const std::string linked          = make_extended_packet("urn:example:lab",
                                                             "Extended",
                                                             "extension-original");
    const std::string guid            = lowercase_hex(packet_guid(linked));
    const std::string main            = make_named_main_packet(guid, "Standard",
                                                               "standard-kept");
    const std::vector<std::byte> jpeg = make_editable_jpeg(main, guid, linked);
    const MetadataNamedOptions options = named_xmp_options();
    MetaStore source_store;
    const SimpleMetaResult source_read = read_jpeg(jpeg, &source_store);
    ASSERT_EQ(source_read.xmp.status, XmpDecodeStatus::Ok);
    EXPECT_TRUE(has_xmp_value(source_store, "urn:example:lab", "Standard",
                              "standard-kept"));
    EXPECT_TRUE(has_xmp_value(source_store, "urn:example:lab", "Extended",
                              "extension-original"));
    const MetadataAssignment create[] = { { "XMP-lab:Added", "created-value" } };
    std::vector<std::byte> edited;
    const MetadataCreateOnlyResult created
        = create_missing_metadata(jpeg, create, &edited, options);
    ASSERT_TRUE(created.ok())
        << metadata_create_only_status_name(created.status);
    EXPECT_EQ(created.created, 1U);

    MetaStore store;
    SimpleMetaResult read = read_jpeg(edited, &store);
    ASSERT_EQ(read.xmp.status, XmpDecodeStatus::Ok);
    EXPECT_TRUE(
        has_xmp_value(store, "urn:example:lab", "Added", "created-value"));
    EXPECT_TRUE(
        has_xmp_value(store, "urn:example:lab", "Standard", "standard-kept"));
    EXPECT_TRUE(has_xmp_value(store, "urn:example:lab", "Extended",
                              "extension-original"));

    const std::vector<std::byte> before_replay = edited;
    const MetadataCreateOnlyResult replay
        = create_missing_metadata(edited, create, &edited, options);
    ASSERT_TRUE(replay.ok()) << metadata_create_only_status_name(replay.status);
    EXPECT_EQ(replay.created, 0U);
    EXPECT_EQ(edited, before_replay);

    const MetadataAssignment replace[] = {
        { "XMP-lab:Extended", "extension-replaced" },
    };
    const MetadataNamedEditResult replaced
        = edit_named_metadata(edited, MetadataNamedEditMode::Replace, replace,
                              &edited, options);
    ASSERT_TRUE(replaced.ok())
        << metadata_named_edit_status_name(replaced.status);
    MetaStore replaced_store;
    read = read_jpeg(edited, &replaced_store);
    ASSERT_EQ(read.xmp.status, XmpDecodeStatus::Ok);
    EXPECT_EQ(count_xmp_path(replaced_store, "urn:example:lab", "Extended"),
              1U);
    EXPECT_TRUE(has_xmp_value(replaced_store, "urn:example:lab", "Extended",
                              "extension-replaced"));
    EXPECT_TRUE(has_xmp_value(replaced_store, "urn:example:lab", "Standard",
                              "standard-kept"));
    EXPECT_TRUE(has_xmp_value(replaced_store, "urn:example:lab", "Added",
                              "created-value"));

    const MetadataAssignment remove[] = { { "XMP-lab:Extended", {} } };
    const MetadataNamedEditResult removed
        = edit_named_metadata(edited, MetadataNamedEditMode::Remove, remove,
                              &edited, options);
    ASSERT_TRUE(removed.ok())
        << metadata_named_edit_status_name(removed.status);
    MetaStore removed_store;
    read = read_jpeg(edited, &removed_store);
    ASSERT_EQ(read.xmp.status, XmpDecodeStatus::Ok);
    EXPECT_EQ(count_xmp_path(removed_store, "urn:example:lab", "Extended"), 0U);
    EXPECT_TRUE(has_xmp_value(removed_store, "urn:example:lab", "Standard",
                              "standard-kept"));
    EXPECT_TRUE(has_xmp_value(removed_store, "urn:example:lab", "Added",
                              "created-value"));
}


TEST(JpegExtendedXmpNamedEditing, RefusesMalformedOrAmbiguousLinkedGroups)
{
    const MetadataNamedOptions options = named_xmp_options();
    const MetadataAssignment create[]  = {
        { "XMP-lab:Added", "attempted-value" },
    };
    const std::string linked    = make_extended_packet("urn:example:lab",
                                                       "Extended",
                                                       "extension-original");
    const std::string good_guid = lowercase_hex(packet_guid(linked));
    const std::string main      = make_named_main_packet(good_guid, "Standard",
                                                         "standard-kept");

    constexpr std::string_view kBadGuid = "00000000000000000000000000000000";
    const std::vector<std::byte> damaged_digest
        = make_editable_jpeg(make_named_main_packet(kBadGuid, "Standard",
                                                    "standard-kept"),
                             kBadGuid, linked);
    expect_named_create_refused(damaged_digest, create, options);

    const std::vector<std::byte> missing_chunk
        = make_editable_jpeg(main, good_guid, linked, {}, {}, true);
    expect_named_create_refused(missing_chunk, create, options);

    const std::vector<std::byte> overlapping_chunk
        = make_editable_jpeg(main, good_guid, linked, {}, {}, false, true);
    expect_named_create_refused(overlapping_chunk, create, options);

    const std::string orphan = make_extended_packet("urn:example:lab", "Shared",
                                                    "orphan-value");
    const std::string orphan_guid = lowercase_hex(packet_guid(orphan));
    const std::vector<std::byte> with_orphan
        = make_editable_jpeg(main, good_guid, linked, orphan_guid, orphan);
    expect_named_create_refused(with_orphan, create, options);

    const std::string unlinked_standard
        = make_named_main_packet({}, "OtherStandard", "second-standard", false);
    const std::vector<std::byte> with_unlinked_standard
        = make_editable_jpeg(main, good_guid, linked, {}, {}, false, false,
                             unlinked_standard);
    expect_named_create_refused(with_unlinked_standard, create, options);
    expect_named_create_refused(make_editable_jpeg(unlinked_standard, good_guid,
                                                   linked),
                                create, options);
    expect_named_create_refused(make_editable_jpeg(main, good_guid, linked, {},
                                                   {}, false, false, {}, true),
                                create, options);

    // Content can be perfectly readable, but still unsafe to change.
    const std::string read_only
        = "<?xpacket begin='' id='W5M0MpCehiHzreSzNTczkc9d'?>" + main
          + "<?xpacket end='r'?>";
    expect_named_create_refused(make_editable_jpeg(read_only, good_guid, linked),
                                create, options);
    for (const auto* child : { "<Unqualified/>", "<rdf:ID/>", "<x:xmptk/>" }) {
        SCOPED_TRACE(child);
        std::string scoped = main;
        scoped.insert(scoped.find("</rdf:Description>"), child);
        expect_named_create_refused(make_editable_jpeg(scoped, good_guid,
                                                       linked),
                                    create, options);
    }
    for (const auto* attribute :
         { "rdf:about='urn:different' ", "xml:lang='en' ",
           "xml:base='urn:base' ", "rdf:nodeID='subject' " }) {
        SCOPED_TRACE(attribute);
        std::string scoped = main;
        scoped.insert(scoped.find("xmlns:lab="), attribute);
        expect_named_create_refused(make_editable_jpeg(scoped, good_guid,
                                                       linked),
                                    create, options);
    }

    constexpr std::string_view kOtherGuid = "7FCE20B858A88C400F4D9E5521D12EAB";
    const std::string conflict = make_named_main_packet(kOtherGuid, "Standard",
                                                        "standard-kept");
    const std::vector<std::byte> conflicting_link
        = make_editable_jpeg(main, good_guid, linked, {}, {}, false, false,
                             conflict);
    expect_named_create_refused(conflicting_link, create, options);

    const std::vector<std::byte> duplicate_standard
        = make_editable_jpeg(main, good_guid, linked, {}, {}, false, false,
                             main);
    expect_named_create_refused(duplicate_standard, create, options);

    const std::string shared_extension
        = make_extended_packet("urn:example:lab", "Shared", "same-value");
    const std::string shared_guid = lowercase_hex(
        packet_guid(shared_extension));
    const std::string shared_main
        = make_named_main_packet(shared_guid, "Shared", "same-value");
    const std::vector<std::byte> duplicate_property
        = make_editable_jpeg(shared_main, shared_guid, shared_extension);
    expect_named_create_refused(duplicate_property, create, options);

    // Digest comparison accepts lowercase. The link and all chunk IDs
    // still have to match byte for byte.
    const std::string other_case = packet_guid(linked);
    ASSERT_NE(other_case, good_guid);
    const std::string mismatch = make_named_main_packet(other_case, "Standard",
                                                        "standard-kept");
    expect_named_create_refused(make_editable_jpeg(mismatch, good_guid, linked),
                                create, options);
}


TEST(JpegExtendedXmpNamedEditing, PreservesUnselectedMarkupOnRemoval)
{
    const auto options                 = named_xmp_options();
    const MetadataAssignment remove[]  = { { "XMP-lab:Extended", {} } };
    const MetadataAssignment replace[] = {
        { "XMP-lab:Extended", "changed" },
    };
    for (const bool keep_standard : { true, false }) {
        SCOPED_TRACE(keep_standard);
        std::string extension = make_extended_packet("urn:example:lab",
                                                     "Extended", "original");
        extension.insert(extension.find("</rdf:Description>"), "<!-- keep -->");
        const std::string guid = packet_guid(extension);
        std::string main = make_named_main_packet(guid, "Standard", "retained");
        if (!keep_standard) {
            main.erase(main.find("<lab:Standard>"),
                       std::string_view("<lab:Standard>retained</lab:Standard>")
                           .size());
        }
        const auto input = make_editable_jpeg(main, guid, extension);
        std::vector<std::byte> edited;
        const auto changed = edit_named_metadata(input,
                                                 MetadataNamedEditMode::Replace,
                                                 replace, &edited, options);
        ASSERT_TRUE(changed.ok())
            << metadata_named_edit_status_name(changed.status);
        const std::string_view raw(reinterpret_cast<const char*>(edited.data()),
                                   edited.size());
        EXPECT_NE(raw.find("<!-- keep -->"), raw.npos);
        const auto before = edited;
        const auto result = edit_named_metadata(edited,
                                                MetadataNamedEditMode::Remove,
                                                remove, &edited, options);
        EXPECT_EQ(result.status, MetadataNamedEditStatus::UnsafeCarrier);
        EXPECT_EQ(edited, before);
    }
}


TEST(JpegExtendedXmpNamedEditing, RemovesLinkOnlyMainAndKeepsExplicitSubject)
{
    constexpr std::string_view rdf
        = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";
    const MetadataAssignment remove[] = { { "XMP-lab:Extended", {} } };
    const auto options                = named_xmp_options();
    for (const bool subject : { false, true }) {
        SCOPED_TRACE(subject);
        std::string start = "<r:RDF xmlns:r='";
        start.append(rdf);
        start.append("'><r:Description ");
        if (subject)
            start.append("r:about='urn:test:A&amp;B' ");
        const std::string extension
            = start
              + "xmlns:q='urn:example:lab' q:Extended='original' /></r:RDF>";
        const std::string guid = packet_guid(extension);
        const std::string main
            = start
              + "xmlns:n='http://ns.adobe.com/xmp/note/'>"
                "<n:HasExtendedXMP>"
              + guid + "</n:HasExtendedXMP></r:Description></r:RDF>";
        const auto jpeg = make_editable_jpeg(main, guid, extension);
        std::vector<std::byte> output;
        const auto result = edit_named_metadata(jpeg,
                                                MetadataNamedEditMode::Remove,
                                                remove, &output, options);
        ASSERT_TRUE(result.ok())
            << metadata_named_edit_status_name(result.status);
        EXPECT_EQ(result.removed, 1U);
        MetaStore store;
        const auto read = read_jpeg(output, &store);
        if (subject) {
            EXPECT_EQ(read.xmp.status, XmpDecodeStatus::Ok);
            EXPECT_EQ(read.xmp.entries_decoded, 1U);
            EXPECT_TRUE(has_xmp_value(store, rdf, "About", "urn:test:A&B"));
        } else {
            const auto fixture = container_test::make_jpeg_fixture();
            std::vector<std::byte> expected { std::byte { 0xFF },
                                              std::byte { 0xD8 } };
            expected.insert(expected.end(),
                            fixture.bytes.begin()
                                + static_cast<std::ptrdiff_t>(
                                    fixture.scan_offset),
                            fixture.bytes.end());
            EXPECT_EQ(output, expected);
        }
    }
}

#endif
}  // namespace openmeta
