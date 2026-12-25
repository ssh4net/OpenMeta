// SPDX-License-Identifier: Apache-2.0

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

#endif
}  // namespace openmeta
