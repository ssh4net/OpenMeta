// SPDX-License-Identifier: Apache-2.0

#include "openmeta/simple_meta.h"
#include "openmeta/xmp_structure.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace openmeta {

#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
namespace {

    static void append_bytes(std::string_view s, std::vector<std::byte>* out)
    {
        for (size_t i = 0; i < s.size(); ++i) {
            out->push_back(std::byte { static_cast<unsigned char>(s[i]) });
        }
    }


    static void append_u16be(uint16_t v, std::vector<std::byte>* out)
    {
        out->push_back(
            std::byte { static_cast<unsigned char>((v >> 8) & 0xFF) });
        out->push_back(std::byte { static_cast<unsigned char>(v & 0xFF) });
    }


    static void append_u32be(uint32_t v, std::vector<std::byte>* out)
    {
        out->push_back(
            std::byte { static_cast<unsigned char>((v >> 24) & 0xFF) });
        out->push_back(
            std::byte { static_cast<unsigned char>((v >> 16) & 0xFF) });
        out->push_back(
            std::byte { static_cast<unsigned char>((v >> 8) & 0xFF) });
        out->push_back(std::byte { static_cast<unsigned char>(v & 0xFF) });
    }


    static void append_irb_resource(uint16_t id,
                                    std::span<const std::byte> payload,
                                    std::vector<std::byte>* out)
    {
        append_bytes("8BIM", out);
        append_u16be(id, out);
        out->push_back(std::byte { 0x00 });
        out->push_back(std::byte { 0x00 });
        append_u32be(static_cast<uint32_t>(payload.size()), out);
        out->insert(out->end(), payload.begin(), payload.end());
        if ((payload.size() & 1U) != 0U)
            out->push_back(std::byte { 0x00 });
    }


    static std::vector<std::byte>
    make_simple_meta_psd(std::span<const std::byte> resources)
    {
        std::vector<std::byte> out;
        append_bytes("8BPS", &out);
        append_u16be(1U, &out);
        out.insert(out.end(), 6U, std::byte { 0x00 });
        append_u16be(1U, &out);  // channels
        append_u32be(1U, &out);  // height
        append_u32be(1U, &out);  // width
        append_u16be(8U, &out);  // depth
        append_u16be(1U, &out);  // grayscale
        append_u32be(0U, &out);  // color mode data
        append_u32be(static_cast<uint32_t>(resources.size()), &out);
        out.insert(out.end(), resources.begin(), resources.end());
        append_u32be(0U, &out);  // layer and mask data
        append_u16be(0U, &out);  // raw image compression
        out.push_back(std::byte { 0x00 });
        return out;
    }


    static void put_u16le(uint16_t v, size_t off, std::vector<std::byte>* out)
    {
        (*out)[off + 0U] = std::byte { static_cast<unsigned char>(v & 0xFF) };
        (*out)[off + 1U]
            = std::byte { static_cast<unsigned char>((v >> 8) & 0xFF) };
    }


    static void put_u32le(uint32_t v, size_t off, std::vector<std::byte>* out)
    {
        (*out)[off + 0U] = std::byte { static_cast<unsigned char>(v & 0xFF) };
        (*out)[off + 1U]
            = std::byte { static_cast<unsigned char>((v >> 8) & 0xFF) };
        (*out)[off + 2U]
            = std::byte { static_cast<unsigned char>((v >> 16) & 0xFF) };
        (*out)[off + 3U]
            = std::byte { static_cast<unsigned char>((v >> 24) & 0xFF) };
    }


    static void put_tiff_entry(uint16_t tag, uint16_t type, uint32_t count,
                               uint32_t value_or_offset, size_t off,
                               std::vector<std::byte>* out)
    {
        put_u16le(tag, off + 0U, out);
        put_u16le(type, off + 2U, out);
        put_u32le(count, off + 4U, out);
        put_u32le(value_or_offset, off + 8U, out);
    }


    static void append_jpeg_segment(uint8_t marker,
                                    std::span<const std::byte> payload,
                                    std::vector<std::byte>* out)
    {
        out->push_back(std::byte { 0xFF });
        out->push_back(std::byte { marker });
        append_u16be(static_cast<uint16_t>(payload.size() + 2U), out);
        out->insert(out->end(), payload.begin(), payload.end());
    }


    static std::vector<std::byte> make_minimal_icc()
    {
        std::vector<std::byte> icc(132, std::byte { 0x00 });
        icc[36] = std::byte { 'a' };
        icc[37] = std::byte { 'c' };
        icc[38] = std::byte { 's' };
        icc[39] = std::byte { 'p' };
        put_u32le(0U, 128U, &icc);
        // The ICC header is big-endian; only the size field matters for this
        // smoke path, and a zero size is accepted by the decoder.
        return icc;
    }


    static std::vector<std::byte>
    make_simple_meta_jpeg(std::span<const std::byte> exif_payload)
    {
        std::vector<std::byte> out;
        out.push_back(std::byte { 0xFF });
        out.push_back(std::byte { 0xD8 });
        append_jpeg_segment(0xE1U, exif_payload, &out);
        out.push_back(std::byte { 0xFF });
        out.push_back(std::byte { 0xD9 });
        return out;
    }


    static SimpleMetaResult run_simple_meta(std::span<const std::byte> bytes,
                                            MetaStore* store)
    {
        std::array<ContainerBlockRef, 32> blocks {};
        std::array<ExifIfdRef, 32> ifds {};
        std::vector<std::byte> payload(4096);
        std::vector<uint32_t> payload_parts(64);

        ExifDecodeOptions exif_options;
        PayloadOptions payload_options;
        return simple_meta_read(bytes, *store, blocks, ifds, payload,
                                payload_parts, exif_options, payload_options);
    }


    static std::string_view arena_string(const ByteArena& arena,
                                         ByteSpan span) noexcept
    {
        const std::span<const std::byte> bytes = arena.span(span);
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

    static std::vector<std::byte>
    make_tiff_with_iptc(std::span<const std::byte> iptc, uint16_t type,
                        uint32_t carrier_count)
    {
        const size_t table_end = 8U + 2U + carrier_count * 12U + 4U;
        std::vector<std::byte> tiff(table_end);
        tiff[0U] = std::byte { 'I' };
        tiff[1U] = std::byte { 'I' };
        put_u16le(42U, 2U, &tiff);
        put_u32le(8U, 4U, &tiff);
        put_u16le(static_cast<uint16_t>(carrier_count), 8U, &tiff);
        for (uint32_t i = 0U; i < carrier_count; ++i) {
            const uint32_t offset = static_cast<uint32_t>(table_end
                                                          + i * iptc.size());
            put_tiff_entry(0x83BBU, type, static_cast<uint32_t>(iptc.size()),
                           offset, 10U + i * 12U, &tiff);
            tiff.insert(tiff.end(), iptc.begin(), iptc.end());
        }
        return tiff;
    }

}  // namespace

TEST(SimpleMetaRead, ReadsXmpAfterASkippedExifDirectory)
{
    // The next-IFD pointer leads back to the TIFF header, as in some Samsung
    // files. "II" is not an entry count within the limit.
    std::vector<std::byte> exif;
    append_bytes("Exif", &exif);
    exif.resize(6U + 8U + 2U + 12U + 4U, std::byte { 0 });
    exif[6U] = std::byte { 'I' };
    exif[7U] = std::byte { 'I' };
    put_u16le(42U, 6U + 2U, &exif);
    put_u32le(8U, 6U + 4U, &exif);
    put_u16le(1U, 6U + 8U, &exif);
    put_tiff_entry(0x0112U, 3U, 1U, 1U, 6U + 10U, &exif);
    put_u32le(1U, 6U + 22U, &exif);

    std::vector<std::byte> xmp;
    append_bytes("http://ns.adobe.com/xap/1.0/", &xmp);
    xmp.push_back(std::byte { 0 });
    append_bytes("<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
                 "<r:Description xmlns:p='http://ns.adobe.com/xap/1.0/' "
                 "p:Rating='4'/></r:RDF>",
                 &xmp);

    std::vector<std::byte> jpeg { std::byte { 0xFF }, std::byte { 0xD8 } };
    append_jpeg_segment(0xE1U, exif, &jpeg);
    append_jpeg_segment(0xE1U, xmp, &jpeg);
    jpeg.push_back(std::byte { 0xFF });
    jpeg.push_back(std::byte { 0xD9 });

    MetaStore store;
    const SimpleMetaResult read = run_simple_meta(jpeg, &store);
    EXPECT_EQ(read.exif.status, ExifDecodeStatus::Malformed);
    EXPECT_EQ(read.exif.limit_reason, ExifLimitReason::MaxEntriesPerIfd);
    EXPECT_EQ(read.exif.limit_ifd_offset, 1U);
    EXPECT_EQ(read.exif.entries_decoded, 1U);
    EXPECT_EQ(read.xmp.status, XmpDecodeStatus::Ok);
    EXPECT_EQ(read.xmp.entries_decoded, 1U);
}

TEST(SimpleMetaRead, SharesWorkWithPhotoshopXmpPackets)
{
    std::string packet
        = "<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
          "<r:Description xmlns:p='http://ns.adobe.com/xap/1.0/' "
          "p:Rating='4'/></r:RDF>";
    // Include ordinary packet padding so the first packet has enough
    // remaining work for the parser as well as the copied values.
    packet.resize(32U * 1024U, ' ');
    std::vector<std::byte> app13;
    append_bytes("Photoshop 3.0", &app13);
    app13.push_back(std::byte { 0 });
    append_bytes("8BIM", &app13);
    append_u16be(0x0424U, &app13);
    append_u16be(0U, &app13);
    append_u16be(0U, &app13);
    append_u16be(static_cast<uint16_t>(packet.size()), &app13);
    append_bytes(packet, &app13);
    if (packet.size() % 2U != 0U)
        app13.push_back(std::byte { 0 });

    std::vector<std::byte> jpeg { std::byte { 0xFF }, std::byte { 0xD8 } };
    append_jpeg_segment(0xEDU, app13, &jpeg);
    // Distinct packets must share the same budget. Identical packet bytes
    // are now decoded only once, even across multiple raw resources.
    const size_t rating = packet.find("Rating='4'");
    ASSERT_NE(rating, std::string::npos);
    app13[app13.size() - packet.size() + rating + 8U] = std::byte { '5' };
    append_jpeg_segment(0xEDU, app13, &jpeg);
    jpeg.push_back(std::byte { 0xFF });
    jpeg.push_back(std::byte { 0xD9 });

    std::array<ContainerBlockRef, 4> blocks {};
    std::array<ExifIfdRef, 2> ifds {};
    std::vector<std::byte> payload(app13.size());
    std::array<uint32_t, 4> indices {};
    MetaStore full_store;
    SimpleMetaDecodeOptions options;
    const auto complete = simple_meta_read(jpeg, full_store, blocks, ifds,
                                           payload, indices, options);
    ASSERT_EQ(complete.scan.written, 2U);
    ASSERT_EQ(complete.payload.status, PayloadStatus::Ok);
    ASSERT_GE(complete.xmp.decode_work_bytes, 2U * packet.size());
    ASSERT_GE(complete.decode_work_bytes,
              2U * (app13.size() - 14U) + complete.xmp.decode_work_bytes);

    // Leave room for both raw resources and only one nested XMP packet.
    options.payload.limits.max_total_decode_work_bytes
        = complete.decode_work_bytes - complete.xmp.decode_work_bytes / 2U + 1U;
    MetaStore limited_store;
    const auto limited = simple_meta_read(jpeg, limited_store, blocks, ifds,
                                          payload, indices, options);
    EXPECT_EQ(limited.payload.status, PayloadStatus::LimitExceeded);
    EXPECT_LE(limited.decode_work_bytes,
              options.payload.limits.max_total_decode_work_bytes);
    EXPECT_LT(limited_store.entries().size(), full_store.entries().size());
    size_t decoded = 0U;
    for (const auto& entry : limited_store.entries()) {
        if (entry.key.kind == MetaKeyKind::XmpProperty)
            ++decoded;
    }
    EXPECT_EQ(decoded, 1U);
}

TEST(SimpleMetaRead, IdenticalJpegAndPhotoshopPacketsKeepOneLogicalArray)
{
    const std::string packet
        = "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
          "<rdf:Description xmlns:dc='http://purl.org/dc/elements/1.1/'>"
          "<dc:subject><rdf:Bag><rdf:li>red</rdf:li><rdf:li>red</rdf:li>"
          "</rdf:Bag></dc:subject></rdf:Description></rdf:RDF>";
    std::vector<std::byte> app1, app13;
    append_bytes("http://ns.adobe.com/xap/1.0/", &app1);
    app1.push_back(std::byte { 0 });
    append_bytes(packet, &app1);
    append_bytes("Photoshop 3.0", &app13);
    app13.push_back(std::byte { 0 });
    append_irb_resource(0x0424U, std::as_bytes(std::span(packet)), &app13);
    for (const bool irb_first : { false, true }) {
        std::vector<std::byte> jpeg { std::byte { 0xFF }, std::byte { 0xD8 } };
        if (irb_first)
            append_jpeg_segment(0xEDU, app13, &jpeg);
        append_jpeg_segment(0xE1U, app1, &jpeg);
        append_jpeg_segment(0xE1U, app1, &jpeg);
        if (!irb_first)
            append_jpeg_segment(0xEDU, app13, &jpeg);
        jpeg.push_back(std::byte { 0xFF });
        jpeg.push_back(std::byte { 0xD9 });
        std::array<ContainerBlockRef, 5> blocks {};
        std::array<ExifIfdRef, 2> ifds {};
        std::array<std::byte, 4096U> payload {};
        std::array<uint32_t, 5> indices {};
        MetaStore store;
        const auto read = simple_meta_read(jpeg, store, blocks, ifds, payload,
                                           indices, SimpleMetaDecodeOptions {});
        ASSERT_EQ(read.scan.written, 3U);
        ASSERT_EQ(read.xmp.status, XmpDecodeStatus::Ok);
        uint32_t items = 0U, resources = 0U;
        for (const auto& entry : store.entries()) {
            if (entry.key.kind == MetaKeyKind::PhotoshopIrb)
                ++resources;
            if (entry.key.kind == MetaKeyKind::XmpProperty
                && entry.value.kind == MetaValueKind::Text
                && arena_string(store.arena(), entry.value.data.span) == "red")
                ++items;
        }
        EXPECT_EQ(items, 2U);
        EXPECT_EQ(resources, 1U);
    }
}

TEST(SimpleMetaRead, DecodesPsdXmpPacketOnceAndPreservesStructures)
{
    const std::string packet
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
          "xmlns:test='urn:test:psd-structure' "
          "xmlns:dc='http://purl.org/dc/elements/1.1/'>"
          "<rdf:RDF><rdf:Description>"
          "<test:Record rdf:parseType='Resource'>"
          "<test:Value>once</test:Value>"
          "</test:Record>"
          "<dc:subject><rdf:Bag><rdf:li>same</rdf:li>"
          "<rdf:li>same</rdf:li></rdf:Bag></dc:subject>"
          "</rdf:Description></rdf:RDF></x:xmpmeta>";
    const std::span<const std::byte> packet_bytes(
        reinterpret_cast<const std::byte*>(packet.data()), packet.size());
    std::vector<std::byte> resources;
    append_irb_resource(0x0424U, packet_bytes, &resources);
    append_irb_resource(0x0424U, packet_bytes, &resources);
    const std::vector<std::byte> psd = make_simple_meta_psd(resources);

    std::array<ContainerBlockRef, 8> blocks {};
    std::array<ExifIfdRef, 8> ifds {};
    std::vector<std::byte> payload(4096U);
    std::array<uint32_t, 8> payload_parts {};
    for (uint32_t mode = 0U; mode < 3U; ++mode) {
        MetaStore store;
        SimpleMetaDecodeOptions options;
        if (mode == 1U) {
            options.photoshop_irb.xmp.preserve_custom_structures = true;
        } else if (mode == 2U) {
            options.photoshop_irb.decode_xmp_packet = false;
        } else {
            options.xmp.preserve_custom_structures = true;
        }
        const SimpleMetaResult read = simple_meta_read(psd, store, blocks, ifds,
                                                       payload, payload_parts,
                                                       options);

        EXPECT_EQ(read.scan.status, ScanStatus::Ok);
        if (mode == 2U) {
            EXPECT_EQ(read.xmp.status, XmpDecodeStatus::Unsupported);
            uint32_t source_xmp_entries = 0U;
            for (const Entry& entry : store.entries()) {
                if (entry.key.kind == MetaKeyKind::XmpProperty
                    && arena_string(store.arena(),
                                    entry.key.data.xmp_property.schema_ns)
                           == "urn:test:psd-structure") {
                    ++source_xmp_entries;
                }
            }
            EXPECT_EQ(source_xmp_entries, 0U);
            continue;
        }
        EXPECT_EQ(read.xmp.status, XmpDecodeStatus::Ok);
        uint32_t values            = 0U;
        uint32_t repeated_items    = 0U;
        uint32_t record_containers = 0U;
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::XmpProperty)
                continue;
            const std::string_view schema
                = arena_string(store.arena(),
                               entry.key.data.xmp_property.schema_ns);
            const std::string_view path
                = arena_string(store.arena(),
                               entry.key.data.xmp_property.property_path);
            if (schema == "urn:test:psd-structure" && path == "Record"
                && xmp_container_kind(entry) == XmpContainerKind::Struct) {
                ++record_containers;
            }
            if (schema == "urn:test:psd-structure" && path == "Record/Value")
                ++values;
            if (schema == "http://purl.org/dc/elements/1.1/"
                && entry.value.kind == MetaValueKind::Text
                && arena_string(store.arena(), entry.value.data.span)
                       == "same") {
                ++repeated_items;
            }
        }
        EXPECT_EQ(record_containers, 1U);
        EXPECT_EQ(values, 1U);
        EXPECT_EQ(repeated_items, 2U);
    }
}


TEST(SimpleMetaRead, DecodesStandaloneXmpPacket)
{
    const std::string xmp
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/'>"
          "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
          "<rdf:Description "
          "xmlns:xmp='http://ns.adobe.com/xap/1.0/' "
          "xmp:CreatorTool='OpenMeta'/>"
          "</rdf:RDF>"
          "</x:xmpmeta>";

    const std::span<const std::byte> file_bytes(
        reinterpret_cast<const std::byte*>(xmp.data()), xmp.size());

    MetaStore store;
    std::array<ContainerBlockRef, 16> blocks {};
    std::array<ExifIfdRef, 16> ifds {};
    std::vector<std::byte> payload(1024);
    std::vector<uint32_t> payload_parts(64);

    ExifDecodeOptions exif_options;
    PayloadOptions payload_options;
    const SimpleMetaResult read
        = simple_meta_read(file_bytes, store, blocks, ifds, payload,
                           payload_parts, exif_options, payload_options);

    EXPECT_EQ(read.xmp.status, XmpDecodeStatus::Ok);
    EXPECT_GT(read.xmp.entries_decoded, 0U);

    store.finalize();
    uint32_t xmp_props = 0;
    for (const Entry& e : store.entries()) {
        if (e.key.kind == MetaKeyKind::XmpProperty
            && !any(e.flags, EntryFlags::Deleted)) {
            xmp_props += 1;
        }
    }
    EXPECT_EQ(xmp_props, read.xmp.entries_decoded);
}

TEST(SimpleMetaRead, StandaloneRdfUsesTheNamespaceOfTheRoot)
{
    constexpr std::string_view packet
        = "<?xml version='1.0'?><!-- header -->"
          "<r:RDF xmlns:r = 'http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
          "<r:Description r:about='' xmlns:xmp='http://ns.adobe.com/xap/1.0/' "
          "xmp:CreatorTool='OpenMeta'/></r:RDF>";
    MetaStore decoded;
    const SimpleMetaResult read
        = run_simple_meta(std::as_bytes(std::span(packet)), &decoded);
    EXPECT_EQ(read.scan.status, ScanStatus::Unsupported);
    EXPECT_EQ(read.xmp.status, XmpDecodeStatus::Ok);
    EXPECT_EQ(read.xmp.entries_decoded, 1U);

    constexpr std::string_view unrelated[] = {
        "<!-- <r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'/> --><root/>",
        "<r:RDF xmlns:r='urn:other' xmlns:t='http://www.w3.org/1999/02/22-rdf-syntax-ns#'/>",
        "<wrapper><r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'/></wrapper>"
    };
    for (const std::string_view xml : unrelated) {
        MetaStore ignored;
        const auto result = run_simple_meta(std::as_bytes(std::span(xml)),
                                            &ignored);
        EXPECT_EQ(result.xmp.status, XmpDecodeStatus::Unsupported);
        EXPECT_EQ(result.xmp.entries_decoded, 0U);
    }
}

TEST(SimpleMetaRead, StandaloneUtf16XmpUsesTheNamespaceOfTheRoot)
{
    constexpr std::u16string_view packets[] = {
        u"\ufeff<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
        u"<r:Description xmlns:p='urn:studio' p:Caption='label'/></r:RDF>",
        u"<m:xmpmeta xmlns:m='adobe:ns:meta/'>"
        u"<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
        u"<r:Description xmlns:p='urn:studio' p:Caption='label'/></r:RDF></m:xmpmeta>"
    };
    for (const std::u16string_view packet : packets) {
        MetaStore store;
        const auto result = run_simple_meta(std::as_bytes(std::span(packet)),
                                            &store);
        EXPECT_EQ(result.xmp.status, XmpDecodeStatus::Ok);
        EXPECT_EQ(result.xmp.entries_decoded, 1U);
    }
    constexpr std::u16string_view other
        = u"\ufeff<r:RDF xmlns:r='urn:unrelated'/>";
    MetaStore ignored;
    const auto unknown = run_simple_meta(std::as_bytes(std::span(other)),
                                         &ignored);
    EXPECT_EQ(unknown.xmp.status, XmpDecodeStatus::Unsupported);
    EXPECT_EQ(unknown.xmp.entries_decoded, 0U);
}

TEST(SimpleMetaRead, DecodesXmpPacketInsideExifPayload)
{
    const std::string xml
        = "<xmp:xmpmeta xmlns:xmp='adobe:ns:meta/'>"
          "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
          "<rdf:Description xmlns:xmp='http://ns.adobe.com/xap/1.0/'>"
          "<xmp:Rating>0</xmp:Rating>"
          "</rdf:Description>"
          "</rdf:RDF>"
          "</xmp:xmpmeta>";

    std::vector<std::byte> app1;
    append_bytes(std::string_view("Exif\0\0", 6U), &app1);
    std::vector<std::byte> tiff(14U, std::byte { 0x00 });
    tiff[0] = std::byte { 'I' };
    tiff[1] = std::byte { 'I' };
    put_u16le(42U, 2U, &tiff);
    put_u32le(8U, 4U, &tiff);
    put_u16le(0U, 8U, &tiff);
    put_u32le(0U, 10U, &tiff);
    app1.insert(app1.end(), tiff.begin(), tiff.end());
    // A URL with the same prefix but no NUL terminator is not a packet.
    append_bytes("http://ns.adobe.com/xap/1.0/notes", &app1);
    MetaStore no_packet;
    const auto absent = run_simple_meta(make_simple_meta_jpeg(app1),
                                        &no_packet);
    EXPECT_EQ(absent.xmp.entries_decoded, 0U);
    append_bytes(std::string_view("http://ns.adobe.com/xap/1.1/\0", 29U),
                 &app1);
    append_bytes(std::string_view("http://ns.adobe.com/xap/1.0/\0", 29U),
                 &app1);
    append_bytes(xml, &app1);

    const std::vector<std::byte> jpg = make_simple_meta_jpeg(app1);
    MetaStore store;
    const SimpleMetaResult read = run_simple_meta(jpg, &store);

    EXPECT_EQ(read.xmp.status, XmpDecodeStatus::Ok);
    EXPECT_GT(read.xmp.entries_decoded, 0U);
}

TEST(SimpleMetaRead, DecodesIccAndIptcStoredInExifTags)
{
    const std::vector<std::byte> icc = make_minimal_icc();
    const std::byte iptc_raw[]       = {
        std::byte { 0x1C }, std::byte { 0x02 }, std::byte { 0x00 },
        std::byte { 0x00 }, std::byte { 0x02 }, std::byte { 0x00 },
        std::byte { 0x02 },
    };
    const std::span<const std::byte> iptc(iptc_raw, sizeof(iptc_raw));

    std::vector<std::byte> tiff(8U + 2U + 2U * 12U + 4U, std::byte { 0x00 });
    tiff[0] = std::byte { 'I' };
    tiff[1] = std::byte { 'I' };
    put_u16le(42U, 2U, &tiff);
    put_u32le(8U, 4U, &tiff);
    put_u16le(2U, 8U, &tiff);

    const uint32_t data_off = static_cast<uint32_t>(tiff.size());
    put_tiff_entry(0x83BBU, 1U, static_cast<uint32_t>(iptc.size()), data_off,
                   10U, &tiff);
    put_tiff_entry(0x8773U, 7U, static_cast<uint32_t>(icc.size()),
                   data_off + static_cast<uint32_t>(iptc.size()), 22U, &tiff);

    tiff.insert(tiff.end(), iptc.begin(), iptc.end());
    tiff.insert(tiff.end(), icc.begin(), icc.end());

    std::vector<std::byte> app1;
    append_bytes(std::string_view("Exif\0\0", 6U), &app1);
    app1.insert(app1.end(), tiff.begin(), tiff.end());

    const std::vector<std::byte> jpg = make_simple_meta_jpeg(app1);
    MetaStore store;
    const SimpleMetaResult read = run_simple_meta(jpg, &store);

    EXPECT_EQ(read.exif.status, ExifDecodeStatus::Ok);

    uint32_t icc_entries  = 0;
    uint32_t iptc_entries = 0;
    for (const Entry& e : store.entries()) {
        if (e.key.kind == MetaKeyKind::IccHeaderField) {
            icc_entries += 1U;
        } else if (e.key.kind == MetaKeyKind::IptcDataset) {
            iptc_entries += 1U;
        }
    }
    EXPECT_GT(icc_entries, 0U);
    EXPECT_GT(iptc_entries, 0U);
    MetaStore direct;
    const auto scanned = run_simple_meta(tiff, &direct);
    ASSERT_EQ(scanned.exif.status, ExifDecodeStatus::Ok);
    uint32_t direct_icc  = 0U;
    uint32_t direct_iptc = 0U;
    for (const auto& entry : direct.entries()) {
        if (entry.key.kind == MetaKeyKind::IccHeaderField)
            ++direct_icc;
        if (entry.key.kind == MetaKeyKind::IptcDataset)
            ++direct_iptc;
    }
    EXPECT_EQ(direct_icc, icc_entries);
    EXPECT_EQ(direct_iptc, iptc_entries);
}

TEST(SimpleMetaRead, TiffIptcTagIsDecodedOncePerPhysicalCarrier)
{
    const std::array<std::byte, 12U> iptc {
        std::byte { 0x1CU }, std::byte { 0x02U }, std::byte { 0x19U },
        std::byte { 0U },    std::byte { 1U },    std::byte { 'a' },
        std::byte { 0x1CU }, std::byte { 0x02U }, std::byte { 0x19U },
        std::byte { 0U },    std::byte { 1U },    std::byte { 'a' },
    };
    const std::array<uint16_t, 2U> types { 1U, 7U };
    for (const uint16_t type : types) {
        for (const uint32_t carriers : { 1U, 2U }) {
            const auto tiff = make_tiff_with_iptc(iptc, type, carriers);
            MetaStore store;
            const SimpleMetaResult read = run_simple_meta(tiff, &store);
            ASSERT_EQ(read.exif.status, ExifDecodeStatus::Ok);
            uint32_t datasets   = 0U;
            uint32_t raw_fields = 0U;
            for (const Entry& entry : store.entries()) {
                if (entry.key.kind == MetaKeyKind::IptcDataset) {
                    ++datasets;
                } else if (entry.key.kind == MetaKeyKind::ExifTag
                           && entry.key.data.exif_tag.tag == 0x83BBU) {
                    ++raw_fields;
                    EXPECT_EQ(entry.origin.wire_type.code, type);
                    EXPECT_EQ(entry.origin.wire_count, iptc.size());
                    const auto raw = store.arena().span(entry.value.data.span);
                    EXPECT_TRUE(std::equal(raw.begin(), raw.end(), iptc.begin(),
                                           iptc.end()));
                }
            }
            EXPECT_EQ(raw_fields, carriers);
            EXPECT_EQ(datasets, 2U * carriers)
                << "type " << type << " carrier count " << carriers;
        }
    }
}

TEST(SimpleMetaRead, TiffIptcSelectionDoesNotDependOnPublicIfdCapacity)
{
    const std::array<std::byte, 6U> iptc {
        std::byte { 0x1CU }, std::byte { 0x02U }, std::byte { 0x19U },
        std::byte { 0U },    std::byte { 1U },    std::byte { 'a' },
    };
    auto tiff       = make_tiff_with_iptc(iptc, 7U, 1U);
    const auto next = static_cast<uint32_t>(tiff.size());
    put_u32le(next, 22U, &tiff);
    tiff.resize(next + 18U);
    put_u16le(1U, next, &tiff);
    put_tiff_entry(0x83BBU, 7U, 6U, next + 18U, next + 2U, &tiff);
    tiff.insert(tiff.end(), iptc.begin(), iptc.end());
    for (const uint32_t capacity : { 0U, 1U, 2U, 256U }) {
        SCOPED_TRACE(capacity);
        MetaStore store;
        std::array<ContainerBlockRef, 8> blocks {};
        std::array<ExifIfdRef, 256> ifds {};
        std::array<std::byte, 512> payload {};
        std::array<uint32_t, 8> parts {};
        const auto read = simple_meta_read(tiff, store, blocks,
                                           std::span(ifds).first(capacity),
                                           payload, parts, ExifDecodeOptions {},
                                           PayloadOptions {});
        ASSERT_EQ(read.scan.status, ScanStatus::Ok);
        EXPECT_EQ(read.exif.status, capacity == 1U
                                        ? ExifDecodeStatus::OutputTruncated
                                        : ExifDecodeStatus::Ok);
        EXPECT_EQ(read.exif.ifds_needed, 2U);
        EXPECT_EQ(read.exif.ifds_written, std::min(capacity, 2U));
        if (capacity) {
            EXPECT_EQ(ifds[0].offset, 8U);
        }
        if (capacity >= 2U) {
            EXPECT_EQ(ifds[1].offset, next);
        }
        EXPECT_EQ(std::count_if(store.entries().begin(), store.entries().end(),
                                [](const Entry& e) {
                                    return e.key.kind
                                           == MetaKeyKind::IptcDataset;
                                }),
                  2);
    }
}

#else

TEST(SimpleMetaRead, ExpatNotEnabled)
{
    GTEST_SKIP()
        << "OPENMETA_HAS_EXPAT is not enabled; standalone XMP decode is unavailable.";
}

#endif

}  // namespace openmeta
