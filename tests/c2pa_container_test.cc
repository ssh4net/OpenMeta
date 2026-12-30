// SPDX-License-Identifier: Apache-2.0

#include "jumbf_test_fixture.h"
#include "openmeta/simple_meta.h"

#include "openmeta/meta_key.h"
#include "openmeta/metadata_transfer.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#if defined(OPENMETA_HAS_BROTLI) && OPENMETA_HAS_BROTLI \
    && defined(OPENMETA_HAS_BROTLI_ENCODER) && OPENMETA_HAS_BROTLI_ENCODER
#    include <brotli/encode.h>
#endif

namespace openmeta {
namespace {

    static void append_u16be(std::vector<std::byte>* out, uint16_t v)
    {
        out->push_back(std::byte { static_cast<uint8_t>((v >> 8) & 0xFFU) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 0) & 0xFFU) });
    }

    static void append_u32be(std::vector<std::byte>* out, uint32_t v)
    {
        out->push_back(std::byte { static_cast<uint8_t>((v >> 24) & 0xFFU) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 16) & 0xFFU) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 8) & 0xFFU) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 0) & 0xFFU) });
    }

    static void append_u32le(std::vector<std::byte>* out, uint32_t v)
    {
        out->push_back(std::byte { static_cast<uint8_t>((v >> 0) & 0xFFU) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 8) & 0xFFU) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 16) & 0xFFU) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 24) & 0xFFU) });
    }

    static void append_fullbox_header(std::vector<std::byte>* out,
                                      uint8_t version)
    {
        out->push_back(std::byte { version });
        out->push_back(std::byte { 0 });
        out->push_back(std::byte { 0 });
        out->push_back(std::byte { 0 });
    }

    static void append_fourcc(std::vector<std::byte>* out, uint32_t f)
    {
        out->push_back(std::byte { static_cast<uint8_t>((f >> 24) & 0xFFU) });
        out->push_back(std::byte { static_cast<uint8_t>((f >> 16) & 0xFFU) });
        out->push_back(std::byte { static_cast<uint8_t>((f >> 8) & 0xFFU) });
        out->push_back(std::byte { static_cast<uint8_t>((f >> 0) & 0xFFU) });
    }

    static void append_bytes(std::vector<std::byte>* out, std::string_view s)
    {
        for (char c : s) {
            out->push_back(std::byte { static_cast<uint8_t>(c) });
        }
    }

    static void append_bmff_box(std::vector<std::byte>* out, uint32_t type,
                                std::span<const std::byte> payload)
    {
        append_u32be(out, static_cast<uint32_t>(8U + payload.size()));
        append_fourcc(out, type);
        out->insert(out->end(), payload.begin(), payload.end());
    }

    static void append_jpeg_segment(std::vector<std::byte>* out,
                                    uint16_t marker,
                                    std::span<const std::byte> payload)
    {
        out->push_back(std::byte { 0xFF });
        out->push_back(std::byte { static_cast<uint8_t>(marker & 0xFFU) });
        const uint16_t seg_len = static_cast<uint16_t>(payload.size() + 2U);
        append_u16be(out, seg_len);
        out->insert(out->end(), payload.begin(), payload.end());
    }

    static void append_png_chunk(std::vector<std::byte>* out, uint32_t type,
                                 std::span<const std::byte> data)
    {
        append_u32be(out, static_cast<uint32_t>(data.size()));
        append_fourcc(out, type);
        out->insert(out->end(), data.begin(), data.end());
        append_u32be(out, 0);  // crc ignored by scanner
    }

    static std::vector<std::byte> make_sample_jumbf_payload()
    {
        // cbor payload: { "a": 1 }
        const std::vector<std::byte> cbor_payload = {
            std::byte { 0xA1 },
            std::byte { 0x61 },
            std::byte { 0x61 },
            std::byte { 0x01 },
        };

        const auto jumd_payload = openmeta::jumbf_test::cbor_description(
            "c2pa");
        std::vector<std::byte> jumd_box;
        append_bmff_box(&jumd_box, fourcc('j', 'u', 'm', 'd'), jumd_payload);

        std::vector<std::byte> cbor_box;
        append_bmff_box(&cbor_box, fourcc('c', 'b', 'o', 'r'), cbor_payload);

        std::vector<std::byte> jumb_payload;
        jumb_payload.insert(jumb_payload.end(), jumd_box.begin(),
                            jumd_box.end());
        jumb_payload.insert(jumb_payload.end(), cbor_box.begin(),
                            cbor_box.end());

        std::vector<std::byte> jumb_box;
        append_bmff_box(&jumb_box, fourcc('j', 'u', 'm', 'b'), jumb_payload);
        return jumb_box;
    }

    static std::vector<std::byte>
    make_bmff_meta_jumbf_item_file(uint32_t major_brand, uint32_t item_type,
                                   std::string_view item_name,
                                   std::string_view content_type)
    {
        const std::vector<std::byte> jumb_box = make_sample_jumbf_payload();

        std::vector<std::byte> infe_payload;
        append_fullbox_header(&infe_payload, 2);
        append_u16be(&infe_payload, 1);  // item_ID
        append_u16be(&infe_payload, 0);  // protection
        append_fourcc(&infe_payload, item_type);
        append_bytes(&infe_payload, item_name);
        infe_payload.push_back(std::byte { 0x00 });
        if (item_type == fourcc('m', 'i', 'm', 'e')) {
            append_bytes(&infe_payload, content_type);
            infe_payload.push_back(std::byte { 0x00 });
            // Optional content-encoding string: empty.
            infe_payload.push_back(std::byte { 0x00 });
        }
        std::vector<std::byte> infe_box;
        append_bmff_box(&infe_box, fourcc('i', 'n', 'f', 'e'), infe_payload);

        std::vector<std::byte> iinf_payload;
        append_fullbox_header(&iinf_payload, 2);
        append_u32be(&iinf_payload, 1);  // entry_count
        iinf_payload.insert(iinf_payload.end(), infe_box.begin(),
                            infe_box.end());
        std::vector<std::byte> iinf_box;
        append_bmff_box(&iinf_box, fourcc('i', 'i', 'n', 'f'), iinf_payload);

        std::vector<std::byte> idat_payload(jumb_box.begin(), jumb_box.end());
        std::vector<std::byte> idat_box;
        append_bmff_box(&idat_box, fourcc('i', 'd', 'a', 't'), idat_payload);

        std::vector<std::byte> iloc_payload;
        append_fullbox_header(&iloc_payload, 1);
        iloc_payload.push_back(std::byte { 0x44 });  // off_size=4, len_size=4
        iloc_payload.push_back(std::byte { 0x00 });  // base=0, idx=0
        append_u16be(&iloc_payload, 1);              // item_count
        append_u16be(&iloc_payload, 1);              // item_ID
        append_u16be(&iloc_payload, 1);              // construction_method=1
        append_u16be(&iloc_payload, 0);              // data_reference_index
        append_u16be(&iloc_payload, 1);              // extent_count
        append_u32be(&iloc_payload, 0);              // extent_offset
        append_u32be(&iloc_payload, static_cast<uint32_t>(idat_payload.size()));
        std::vector<std::byte> iloc_box;
        append_bmff_box(&iloc_box, fourcc('i', 'l', 'o', 'c'), iloc_payload);

        std::vector<std::byte> meta_payload;
        append_fullbox_header(&meta_payload, 0);
        meta_payload.insert(meta_payload.end(), iinf_box.begin(),
                            iinf_box.end());
        meta_payload.insert(meta_payload.end(), iloc_box.begin(),
                            iloc_box.end());
        meta_payload.insert(meta_payload.end(), idat_box.begin(),
                            idat_box.end());
        std::vector<std::byte> meta_box;
        append_bmff_box(&meta_box, fourcc('m', 'e', 't', 'a'), meta_payload);

        std::vector<std::byte> ftyp_payload;
        append_fourcc(&ftyp_payload, major_brand);
        append_u32be(&ftyp_payload, 0);
        append_fourcc(&ftyp_payload, fourcc('m', 'i', 'f', '1'));

        std::vector<std::byte> file;
        append_bmff_box(&file, fourcc('f', 't', 'y', 'p'), ftyp_payload);
        file.insert(file.end(), meta_box.begin(), meta_box.end());
        return file;
    }

    static bool store_has_jumbf_cbor_key(const MetaStore& store,
                                         std::string_view key)
    {
        MetaKeyView k;
        k.kind                    = MetaKeyKind::JumbfCborKey;
        k.data.jumbf_cbor_key.key = key;
        return !store.find_all(k).empty();
    }

    static bool store_has_jumbf_field(const MetaStore& store,
                                      std::string_view field)
    {
        MetaKeyView k;
        k.kind                   = MetaKeyKind::JumbfField;
        k.data.jumbf_field.field = field;
        return !store.find_all(k).empty();
    }


    TEST(C2paContainers, TransferAuditCountsUnfinalizedAndUnassignedJumbf)
    {
        MetaStore store;
        Entry entry;
        entry.key          = make_jumbf_cbor_key(store.arena(), "vendor.value");
        entry.value        = make_u8(1U);
        entry.origin.block = kInvalidBlockId;
        entry.origin.wire_type  = WireType { WireFamily::Other, 0U };
        entry.origin.wire_count = 1U;
        ASSERT_NE(store.add_entry(entry), kInvalidEntryId);

        const TransferSafetyAudit unfinalized = transfer_safety_audit_from_store(
            store, TransferSafetyMode::CompatibleFile);
        EXPECT_EQ(unfinalized.source_non_c2pa_jumbf, 1U);

        store.finalize();
        const TransferSafetyAudit finalized = transfer_safety_audit_from_store(
            store, TransferSafetyMode::CompatibleFile);
        EXPECT_EQ(finalized.source_non_c2pa_jumbf, 1U);
    }

    TEST(C2paContainers, JpegApp11MultiPartJumbfIntegrated)
    {
        std::vector<std::byte> jpeg;
        jpeg.push_back(std::byte { 0xFF });
        jpeg.push_back(std::byte { 0xD8 });

        const std::vector<std::byte> jumb_box = make_sample_jumbf_payload();
        ASSERT_GT(jumb_box.size(), 8U);

        const std::span<const std::byte> jumb_payload(jumb_box.data() + 8U,
                                                      jumb_box.size() - 8U);
        const size_t mid = jumb_payload.size() / 2U;

        for (uint32_t part = 0; part < 2U; ++part) {
            std::vector<std::byte> seg;
            append_bytes(&seg, "JP");
            seg.push_back(std::byte { 0x00 });
            seg.push_back(std::byte { 0x00 });
            // 1-based sequence numbering: 1, 2.
            append_u32be(&seg, part + 1U);
            // BMFF box header (size/type) repeated per segment.
            seg.insert(seg.end(), jumb_box.begin(), jumb_box.begin() + 8);

            const size_t start = (part == 0U) ? 0U : mid;
            const size_t end   = (part == 0U) ? mid : jumb_payload.size();
            seg.insert(seg.end(),
                       jumb_payload.begin() + static_cast<ptrdiff_t>(start),
                       jumb_payload.begin() + static_cast<ptrdiff_t>(end));

            append_jpeg_segment(&jpeg, 0xFFEB, seg);
        }

        jpeg.push_back(std::byte { 0xFF });
        jpeg.push_back(std::byte { 0xD9 });

        MetaStore store;
        std::array<ContainerBlockRef, 32> blocks {};
        std::array<ExifIfdRef, 16> ifds {};
        std::array<std::byte, 8192> payload {};
        std::array<uint32_t, 128> payload_parts {};
        SimpleMetaDecodeOptions options;

        const SimpleMetaResult read = simple_meta_read(jpeg, store, blocks,
                                                       ifds, payload,
                                                       payload_parts, options);
        EXPECT_EQ(read.scan.status, ScanStatus::Ok);
        EXPECT_EQ(read.jumbf.status, JumbfDecodeStatus::Ok);
        EXPECT_GT(read.jumbf.entries_decoded, 0U);

        store.finalize();
        EXPECT_TRUE(store_has_jumbf_field(store, "c2pa.detected"));
        EXPECT_TRUE(store_has_jumbf_cbor_key(store, "box.0.1.cbor.a"));
    }

    TEST(C2paContainers, JpegApp11C2paAndGenericJumbfGroupsStayDistinct)
    {
        std::vector<std::byte> jpeg           = { std::byte { 0xFF },
                                                  std::byte { 0xD8 } };
        const std::vector<std::byte> c2pa_box = make_sample_jumbf_payload();

        const std::vector<std::byte> vendor_description
            = jumbf_test::cbor_description("vendor");
        const std::array<std::byte, 4U> vendor_cbor = {
            std::byte { 0xA1 },
            std::byte { 0x61 },
            std::byte { 0x78 },
            std::byte { 0x01 },
        };
        std::vector<std::byte> vendor_children;
        append_bmff_box(&vendor_children, fourcc('j', 'u', 'm', 'd'),
                        vendor_description);
        append_bmff_box(&vendor_children, fourcc('c', 'b', 'o', 'r'),
                        vendor_cbor);
        std::vector<std::byte> vendor_box;
        append_bmff_box(&vendor_box, fourcc('j', 'u', 'm', 'b'),
                        vendor_children);

        const std::array<uint16_t, 2U> instances               = { 2U, 7U };
        const std::array<std::span<const std::byte>, 2U> roots = {
            std::span<const std::byte>(c2pa_box.data(), c2pa_box.size()),
            std::span<const std::byte>(vendor_box.data(), vendor_box.size()),
        };
        for (size_t i = 0U; i < roots.size(); ++i) {
            std::vector<std::byte> segment;
            append_bytes(&segment, "JP");
            append_u16be(&segment, instances[i]);
            append_u32be(&segment, 1U);
            segment.insert(segment.end(), roots[i].begin(), roots[i].end());
            append_jpeg_segment(&jpeg, 0xFFEBU, segment);
        }
        jpeg.push_back(std::byte { 0xFF });
        jpeg.push_back(std::byte { 0xD9 });

        std::array<ContainerBlockRef, 8U> scanned_blocks {};
        const ScanResult scan = scan_jpeg(jpeg, scanned_blocks);
        ASSERT_EQ(scan.status, ScanStatus::Ok);
        ASSERT_EQ(scan.written, 2U);
        EXPECT_EQ(scanned_blocks[0].part_count, 1U);
        EXPECT_EQ(scanned_blocks[1].part_count, 1U);
        EXPECT_NE(scanned_blocks[0].group, scanned_blocks[1].group);

        MetaStore store;
        std::array<ContainerBlockRef, 16U> blocks {};
        std::array<ExifIfdRef, 8U> ifds {};
        std::array<std::byte, 8192U> payload {};
        std::array<uint32_t, 128U> payload_parts {};
        SimpleMetaDecodeOptions options;
        const SimpleMetaResult read = simple_meta_read(jpeg, store, blocks,
                                                       ifds, payload,
                                                       payload_parts, options);
        ASSERT_EQ(read.scan.status, ScanStatus::Ok);
        ASSERT_EQ(read.jumbf.status, JumbfDecodeStatus::Ok);
        store.finalize();

        const TransferSafetyAudit audit = transfer_safety_audit_from_store(
            store, TransferSafetyMode::CompatibleFile);
        uint32_t jumbf_fields     = 0U;
        uint32_t jumbf_cbor_keys  = 0U;
        uint32_t unassigned_jumbf = 0U;
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind == MetaKeyKind::JumbfField) {
                ++jumbf_fields;
                unassigned_jumbf += entry.origin.block >= store.block_count();
            } else if (entry.key.kind == MetaKeyKind::JumbfCborKey) {
                ++jumbf_cbor_keys;
                unassigned_jumbf += entry.origin.block >= store.block_count();
            }
        }
        EXPECT_GT(audit.source_c2pa, 0U);
        EXPECT_TRUE(store_has_jumbf_field(store, "c2pa.detected"));
        EXPECT_TRUE(store_has_jumbf_cbor_key(store, "box.0.1.cbor.a"));
        EXPECT_TRUE(store_has_jumbf_cbor_key(store, "box.0.1.cbor.x"));
        EXPECT_GT(audit.source_non_c2pa_jumbf, 0U)
            << "decoded=" << read.jumbf.entries_decoded
            << " blocks=" << store.block_count() << " fields=" << jumbf_fields
            << " cbor_keys=" << jumbf_cbor_keys
            << " unassigned=" << unassigned_jumbf << " block0_entries="
            << (store.block_count() > 0U ? store.entries_in_block(0U).size()
                                         : 0U)
            << " block1_entries="
            << (store.block_count() > 1U ? store.entries_in_block(1U).size()
                                         : 0U);
    }

    TEST(C2paContainers, JpegApp11HeaderOnlyFirstSegmentIntegrated)
    {
        std::vector<std::byte> jpeg;
        jpeg.push_back(std::byte { 0xFF });
        jpeg.push_back(std::byte { 0xD8 });

        const std::vector<std::byte> jumb_box = make_sample_jumbf_payload();
        ASSERT_GT(jumb_box.size(), 8U);

        const std::span<const std::byte> jumb_payload(jumb_box.data() + 8U,
                                                      jumb_box.size() - 8U);

        // Part 1: APP11 preamble + BMFF header only.
        std::vector<std::byte> seg1;
        append_bytes(&seg1, "JP");
        seg1.push_back(std::byte { 0x00 });
        seg1.push_back(std::byte { 0x00 });
        append_u32be(&seg1, 1U);
        seg1.insert(seg1.end(), jumb_box.begin(), jumb_box.begin() + 8);
        append_jpeg_segment(&jpeg, 0xFFEB, seg1);

        // Part 2: APP11 preamble + same BMFF header + full payload bytes.
        std::vector<std::byte> seg2;
        append_bytes(&seg2, "JP");
        seg2.push_back(std::byte { 0x00 });
        seg2.push_back(std::byte { 0x00 });
        append_u32be(&seg2, 2U);
        seg2.insert(seg2.end(), jumb_box.begin(), jumb_box.begin() + 8);
        seg2.insert(seg2.end(), jumb_payload.begin(), jumb_payload.end());
        append_jpeg_segment(&jpeg, 0xFFEB, seg2);

        jpeg.push_back(std::byte { 0xFF });
        jpeg.push_back(std::byte { 0xD9 });

        MetaStore store;
        std::array<ContainerBlockRef, 32> blocks {};
        std::array<ExifIfdRef, 16> ifds {};
        std::array<std::byte, 8192> payload {};
        std::array<uint32_t, 128> payload_parts {};
        SimpleMetaDecodeOptions options;

        const SimpleMetaResult read = simple_meta_read(jpeg, store, blocks,
                                                       ifds, payload,
                                                       payload_parts, options);
        EXPECT_EQ(read.scan.status, ScanStatus::Ok);
        EXPECT_EQ(read.jumbf.status, JumbfDecodeStatus::Ok);
        EXPECT_GT(read.jumbf.entries_decoded, 0U);

        store.finalize();
        EXPECT_TRUE(store_has_jumbf_field(store, "c2pa.detected"));
        EXPECT_TRUE(store_has_jumbf_cbor_key(store, "box.0.1.cbor.a"));
    }

    TEST(C2paContainers, JpegApp11OutOfOrderOneBasedIntegrated)
    {
        std::vector<std::byte> jpeg;
        jpeg.push_back(std::byte { 0xFF });
        jpeg.push_back(std::byte { 0xD8 });

        const std::vector<std::byte> jumb_box = make_sample_jumbf_payload();
        ASSERT_GT(jumb_box.size(), 8U);

        const std::span<const std::byte> jumb_payload(jumb_box.data() + 8U,
                                                      jumb_box.size() - 8U);
        const size_t mid = jumb_payload.size() / 2U;

        // Emit sequence 2 before sequence 1 to exercise out-of-order
        // reconstruction for one-based APP11 multipart streams.
        std::vector<std::byte> seg2;
        append_bytes(&seg2, "JP");
        seg2.push_back(std::byte { 0x00 });
        seg2.push_back(std::byte { 0x00 });
        append_u32be(&seg2, 2U);
        seg2.insert(seg2.end(), jumb_box.begin(), jumb_box.begin() + 8);
        seg2.insert(seg2.end(),
                    jumb_payload.begin() + static_cast<ptrdiff_t>(mid),
                    jumb_payload.end());
        append_jpeg_segment(&jpeg, 0xFFEB, seg2);

        std::vector<std::byte> seg1;
        append_bytes(&seg1, "JP");
        seg1.push_back(std::byte { 0x00 });
        seg1.push_back(std::byte { 0x00 });
        append_u32be(&seg1, 1U);
        seg1.insert(seg1.end(), jumb_box.begin(), jumb_box.begin() + 8);
        seg1.insert(seg1.end(), jumb_payload.begin(),
                    jumb_payload.begin() + static_cast<ptrdiff_t>(mid));
        append_jpeg_segment(&jpeg, 0xFFEB, seg1);

        jpeg.push_back(std::byte { 0xFF });
        jpeg.push_back(std::byte { 0xD9 });

        MetaStore store;
        std::array<ContainerBlockRef, 32> blocks {};
        std::array<ExifIfdRef, 16> ifds {};
        std::array<std::byte, 8192> payload {};
        std::array<uint32_t, 128> payload_parts {};
        SimpleMetaDecodeOptions options;

        const SimpleMetaResult read = simple_meta_read(jpeg, store, blocks,
                                                       ifds, payload,
                                                       payload_parts, options);
        EXPECT_EQ(read.scan.status, ScanStatus::Ok);
        EXPECT_EQ(read.jumbf.status, JumbfDecodeStatus::Ok);
        EXPECT_GT(read.jumbf.entries_decoded, 0U);

        store.finalize();
        EXPECT_TRUE(store_has_jumbf_field(store, "c2pa.detected"));
        EXPECT_TRUE(store_has_jumbf_cbor_key(store, "box.0.1.cbor.a"));
    }


    TEST(C2paContainers, SharesSemanticWorkBetweenJumbfBoxesAndReadAttempts)
    {
        std::vector<std::byte> jxl;
        append_u32be(&jxl, 12U);
        append_fourcc(&jxl, fourcc('J', 'X', 'L', ' '));
        append_u32be(&jxl, 0x0D0A870AU);
        const auto jumb = make_sample_jumbf_payload();
        jxl.insert(jxl.end(), jumb.begin(), jumb.end());
        std::vector<ContainerBlockRef> blocks(4U);
        std::vector<ExifIfdRef> ifds(4U);
        std::vector<std::byte> payload(4096U);
        std::array<uint32_t, 8U> indices {};
        SimpleMetaDecodeOptions options;
        MetaStore one;
        const auto read = simple_meta_read(jxl, one, blocks, ifds, payload,
                                           indices, options);
        ASSERT_EQ(read.jumbf.status, JumbfDecodeStatus::Ok);
        const uint64_t used = read.jumbf.semantic_work_used;
        ASSERT_GT(used, 0U);

        jxl.insert(jxl.end(), jumb.begin(), jumb.end());
        options.jumbf.limits.max_semantic_work = used;
        MetaStore capped;
        const auto two = simple_meta_read(jxl, capped, blocks, ifds, payload,
                                          indices, options);
        ASSERT_EQ(two.scan.written, 2U);
        EXPECT_EQ(two.jumbf.status, JumbfDecodeStatus::LimitExceeded);
        EXPECT_EQ(two.jumbf.semantic_work_used, used);
        EXPECT_EQ(two.jumbf.entries_decoded, read.jumbf.entries_decoded);
        options.jumbf.limits.max_semantic_work = used * 2U;
        MetaStore exact;
        const auto both = simple_meta_read(jxl, exact, blocks, ifds, payload,
                                           indices, options);
        EXPECT_EQ(both.jumbf.status, JumbfDecodeStatus::Ok);
        EXPECT_EQ(both.jumbf.semantic_work_used, used * 2U);
        const auto paths = read.jumbf.cbor_key_path_bytes_used;
        ASSERT_GT(paths, 0U);
        EXPECT_EQ(both.jumbf.cbor_key_path_bytes_used, paths * 2U);
        options.jumbf.limits.max_total_cbor_key_path_bytes = paths;
        MetaStore path_capped;
        const auto path_read = simple_meta_read(jxl, path_capped, blocks, ifds,
                                                payload, indices, options);
        EXPECT_EQ(path_read.jumbf.status, JumbfDecodeStatus::LimitExceeded);
        EXPECT_EQ(path_read.jumbf.cbor_key_path_bytes_used, paths);
        EXPECT_EQ(path_read.jumbf.entries_decoded, read.jumbf.entries_decoded);
        options.jumbf.limits.max_total_cbor_key_path_bytes = 0U;

        std::array<std::byte, 4096U> window {}, values {};
        ReadTransferSourceSnapshotRandomAccessScratch scratch;
        scratch.blocks          = blocks;
        scratch.ifds            = ifds;
        scratch.payload         = payload;
        scratch.payload_indices = indices;
        scratch.read_window     = window;
        scratch.value           = values;
        ReadTransferSourceSnapshotRandomAccessOptions positional;
        positional.policy.jumbf_limits.max_semantic_work = used;
        const auto source   = make_memory_random_access_source(jxl);
        const auto range    = make_random_access_source_range(source, 0U,
                                                              jxl.size());
        const auto snapshot = read_transfer_source_snapshot_random_access(
            range, ContainerFormat::Jxl, scratch, positional);
        EXPECT_EQ(snapshot.status, TransferStatus::LimitExceeded);
        EXPECT_EQ(snapshot.read.jumbf.status, JumbfDecodeStatus::LimitExceeded);
        EXPECT_EQ(snapshot.read.jumbf.semantic_work_used, used);

        // A later EXIF directory needs a larger scratch array. Replaying the
        // first box must not reset the budget used by the first pass.
        jxl.resize(12U + jumb.size());
        std::vector<std::byte> exif;
        append_u32be(&exif, 0U);
        append_bytes(&exif, "MM");
        append_u16be(&exif, 42U);
        append_u32be(&exif, 8U);
        append_u16be(&exif, 0U);
        append_u32be(&exif, 0U);
        append_bmff_box(&jxl, fourcc('E', 'x', 'i', 'f'), exif);
        options.jumbf.limits.max_semantic_work = used;
        ifds.clear();
        MetaStore retried;
        const auto retry = simple_meta_read_growing(jxl, retried, blocks, ifds,
                                                    payload, indices, options);
        EXPECT_EQ(retry.decode_passes, 2U);
        EXPECT_EQ(retry.jumbf.status, JumbfDecodeStatus::LimitExceeded);
        EXPECT_EQ(retry.jumbf.semantic_work_used, used);
    }

    TEST(C2paContainers, PngCaBxJumbfIntegrated)
    {
        std::vector<std::byte> png = {
            std::byte { 0x89 }, std::byte { 0x50 }, std::byte { 0x4E },
            std::byte { 0x47 }, std::byte { 0x0D }, std::byte { 0x0A },
            std::byte { 0x1A }, std::byte { 0x0A },
        };

        const std::vector<std::byte> jumb_box = make_sample_jumbf_payload();
        append_png_chunk(&png, fourcc('c', 'a', 'B', 'X'), jumb_box);
        append_png_chunk(&png, fourcc('I', 'E', 'N', 'D'),
                         std::span<const std::byte> {});

        MetaStore store;
        std::array<ContainerBlockRef, 32> blocks {};
        std::array<ExifIfdRef, 16> ifds {};
        std::array<std::byte, 8192> payload {};
        std::array<uint32_t, 128> payload_parts {};
        SimpleMetaDecodeOptions options;

        const SimpleMetaResult read = simple_meta_read(png, store, blocks, ifds,
                                                       payload, payload_parts,
                                                       options);
        EXPECT_EQ(read.scan.status, ScanStatus::Ok);
        EXPECT_EQ(read.jumbf.status, JumbfDecodeStatus::Ok);

        store.finalize();
        EXPECT_TRUE(store_has_jumbf_field(store, "c2pa.detected"));
        EXPECT_TRUE(store_has_jumbf_cbor_key(store, "box.0.1.cbor.a"));
    }

    TEST(C2paContainers, PngCaBxSplitChunksIntegrated)
    {
        std::vector<std::byte> png = {
            std::byte { 0x89 }, std::byte { 0x50 }, std::byte { 0x4E },
            std::byte { 0x47 }, std::byte { 0x0D }, std::byte { 0x0A },
            std::byte { 0x1A }, std::byte { 0x0A },
        };

        const std::vector<std::byte> jumb_box = make_sample_jumbf_payload();
        ASSERT_GT(jumb_box.size(), 8U);
        const size_t mid = jumb_box.size() / 2U;

        append_png_chunk(&png, fourcc('c', 'a', 'B', 'X'),
                         std::span<const std::byte>(jumb_box.data(), mid));
        append_png_chunk(&png, fourcc('c', 'a', 'B', 'X'),
                         std::span<const std::byte>(
                             jumb_box.data() + static_cast<ptrdiff_t>(mid),
                             jumb_box.size() - mid));
        append_png_chunk(&png, fourcc('I', 'E', 'N', 'D'),
                         std::span<const std::byte> {});

        MetaStore store;
        std::array<ContainerBlockRef, 32> blocks {};
        std::array<ExifIfdRef, 16> ifds {};
        std::array<std::byte, 8192> payload {};
        std::array<uint32_t, 128> payload_parts {};
        SimpleMetaDecodeOptions options;

        const SimpleMetaResult read = simple_meta_read(png, store, blocks, ifds,
                                                       payload, payload_parts,
                                                       options);
        EXPECT_EQ(read.scan.status, ScanStatus::Ok);
        EXPECT_EQ(read.jumbf.status, JumbfDecodeStatus::Ok);

        store.finalize();
        EXPECT_TRUE(store_has_jumbf_field(store, "c2pa.detected"));
        EXPECT_TRUE(store_has_jumbf_cbor_key(store, "box.0.1.cbor.a"));
    }


    TEST(C2paContainers, WebpC2paChunkIntegrated)
    {
        // Minimal RIFF/WEBP with a single "C2PA" chunk containing JUMBF bytes.
        const std::vector<std::byte> jumb_box = make_sample_jumbf_payload();

        std::vector<std::byte> webp;
        append_bytes(&webp, "RIFF");
        append_u32le(&webp, 0);  // filled later
        append_bytes(&webp, "WEBP");

        append_bytes(&webp, "C2PA");
        append_u32le(&webp, static_cast<uint32_t>(jumb_box.size()));
        webp.insert(webp.end(), jumb_box.begin(), jumb_box.end());
        if ((jumb_box.size() & 1U) != 0U) {
            webp.push_back(std::byte { 0x00 });
        }

        const uint32_t riff_size = static_cast<uint32_t>(
            (webp.size() >= 8U) ? (webp.size() - 8U) : 0U);
        webp[4] = std::byte { static_cast<uint8_t>((riff_size >> 0) & 0xFFU) };
        webp[5] = std::byte { static_cast<uint8_t>((riff_size >> 8) & 0xFFU) };
        webp[6] = std::byte { static_cast<uint8_t>((riff_size >> 16) & 0xFFU) };
        webp[7] = std::byte { static_cast<uint8_t>((riff_size >> 24) & 0xFFU) };

        MetaStore store;
        std::array<ContainerBlockRef, 32> blocks {};
        std::array<ExifIfdRef, 16> ifds {};
        std::array<std::byte, 8192> payload {};
        std::array<uint32_t, 128> payload_parts {};
        SimpleMetaDecodeOptions options;

        const SimpleMetaResult read = simple_meta_read(webp, store, blocks,
                                                       ifds, payload,
                                                       payload_parts, options);
        EXPECT_EQ(read.scan.status, ScanStatus::Ok);
        EXPECT_EQ(read.jumbf.status, JumbfDecodeStatus::Ok);

        store.finalize();
        EXPECT_TRUE(store_has_jumbf_field(store, "c2pa.detected"));
        EXPECT_TRUE(store_has_jumbf_cbor_key(store, "box.0.1.cbor.a"));
    }

    TEST(C2paContainers, WebpC2paSplitChunksIntegrated)
    {
        const std::vector<std::byte> jumb_box = make_sample_jumbf_payload();
        ASSERT_GT(jumb_box.size(), 8U);
        const size_t mid = jumb_box.size() / 2U;

        std::vector<std::byte> webp;
        append_bytes(&webp, "RIFF");
        append_u32le(&webp, 0);
        append_bytes(&webp, "WEBP");

        append_bytes(&webp, "C2PA");
        append_u32le(&webp, static_cast<uint32_t>(mid));
        webp.insert(webp.end(), jumb_box.begin(),
                    jumb_box.begin() + static_cast<ptrdiff_t>(mid));
        if ((mid & 1U) != 0U) {
            webp.push_back(std::byte { 0x00 });
        }

        append_bytes(&webp, "C2PA");
        append_u32le(&webp, static_cast<uint32_t>(jumb_box.size() - mid));
        webp.insert(webp.end(), jumb_box.begin() + static_cast<ptrdiff_t>(mid),
                    jumb_box.end());
        if (((jumb_box.size() - mid) & 1U) != 0U) {
            webp.push_back(std::byte { 0x00 });
        }

        const uint32_t riff_size = static_cast<uint32_t>(
            (webp.size() >= 8U) ? (webp.size() - 8U) : 0U);
        webp[4] = std::byte { static_cast<uint8_t>((riff_size >> 0) & 0xFFU) };
        webp[5] = std::byte { static_cast<uint8_t>((riff_size >> 8) & 0xFFU) };
        webp[6] = std::byte { static_cast<uint8_t>((riff_size >> 16) & 0xFFU) };
        webp[7] = std::byte { static_cast<uint8_t>((riff_size >> 24) & 0xFFU) };

        MetaStore store;
        std::array<ContainerBlockRef, 32> blocks {};
        std::array<ExifIfdRef, 16> ifds {};
        std::array<std::byte, 8192> payload {};
        std::array<uint32_t, 128> payload_parts {};
        SimpleMetaDecodeOptions options;

        const SimpleMetaResult read = simple_meta_read(webp, store, blocks,
                                                       ifds, payload,
                                                       payload_parts, options);
        EXPECT_EQ(read.scan.status, ScanStatus::Ok);
        EXPECT_EQ(read.jumbf.status, JumbfDecodeStatus::Ok);

        store.finalize();
        EXPECT_TRUE(store_has_jumbf_field(store, "c2pa.detected"));
        EXPECT_TRUE(store_has_jumbf_cbor_key(store, "box.0.1.cbor.a"));
    }

    TEST(C2paContainers, BmffMetaC2paItemIntegrated)
    {
        const std::array<uint32_t, 3U> brands = {
            fourcc('h', 'e', 'i', 'c'),
            fourcc('a', 'v', 'i', 'f'),
            fourcc('c', 'r', 'x', ' '),
        };

        for (uint32_t brand : brands) {
            const std::vector<std::byte> file = make_bmff_meta_jumbf_item_file(
                brand, fourcc('c', '2', 'p', 'a'), "manifest",
                std::string_view {});

            MetaStore store;
            std::array<ContainerBlockRef, 32> blocks {};
            std::array<ExifIfdRef, 16> ifds {};
            std::array<std::byte, 8192> payload {};
            std::array<uint32_t, 128> payload_parts {};
            SimpleMetaDecodeOptions options;

            const SimpleMetaResult read
                = simple_meta_read(file, store, blocks, ifds, payload,
                                   payload_parts, options);
            EXPECT_EQ(read.scan.status, ScanStatus::Ok);
            EXPECT_EQ(read.jumbf.status, JumbfDecodeStatus::Ok);
            EXPECT_GT(read.jumbf.entries_decoded, 0U);

            store.finalize();
            EXPECT_TRUE(store_has_jumbf_field(store, "c2pa.detected"));
            EXPECT_TRUE(store_has_jumbf_cbor_key(store, "box.0.1.cbor.a"));
        }
    }

    TEST(C2paContainers, BmffMetaMimeC2paJumbfIntegrated)
    {
        const std::array<uint32_t, 3U> brands = {
            fourcc('h', 'e', 'i', 'c'),
            fourcc('a', 'v', 'i', 'f'),
            fourcc('c', 'r', 'x', ' '),
        };

        for (uint32_t brand : brands) {
            const std::vector<std::byte> file = make_bmff_meta_jumbf_item_file(
                brand, fourcc('m', 'i', 'm', 'e'), "manifest",
                "Application/C2PA+JUMBF; charset=UTF-8");

            MetaStore store;
            std::array<ContainerBlockRef, 32> blocks {};
            std::array<ExifIfdRef, 16> ifds {};
            std::array<std::byte, 8192> payload {};
            std::array<uint32_t, 128> payload_parts {};
            SimpleMetaDecodeOptions options;

            const SimpleMetaResult read
                = simple_meta_read(file, store, blocks, ifds, payload,
                                   payload_parts, options);
            EXPECT_EQ(read.scan.status, ScanStatus::Ok);
            EXPECT_EQ(read.jumbf.status, JumbfDecodeStatus::Ok);
            EXPECT_GT(read.jumbf.entries_decoded, 0U);

            store.finalize();
            EXPECT_TRUE(store_has_jumbf_field(store, "c2pa.detected"));
            EXPECT_TRUE(store_has_jumbf_cbor_key(store, "box.0.1.cbor.a"));
        }
    }


#if defined(OPENMETA_HAS_BROTLI) && OPENMETA_HAS_BROTLI \
    && defined(OPENMETA_HAS_BROTLI_ENCODER) && OPENMETA_HAS_BROTLI_ENCODER

    static void append_u16le(std::vector<std::byte>* out, uint16_t v)
    {
        out->push_back(std::byte { static_cast<uint8_t>((v >> 0) & 0xFFU) });
        out->push_back(std::byte { static_cast<uint8_t>((v >> 8) & 0xFFU) });
    }

    static bool store_has_exif_text_value(const MetaStore& store,
                                          std::string_view ifd, uint16_t tag,
                                          std::string_view expected)
    {
        MetaKeyView key;
        key.kind                           = MetaKeyKind::ExifTag;
        key.data.exif_tag.ifd              = ifd;
        key.data.exif_tag.tag              = tag;
        const std::span<const EntryId> ids = store.find_all(key);
        for (size_t i = 0; i < ids.size(); ++i) {
            const Entry& e = store.entry(ids[i]);
            if (e.value.kind != MetaValueKind::Text) {
                continue;
            }
            const std::span<const std::byte> bytes = store.arena().span(
                e.value.data.span);
            const std::string_view text(reinterpret_cast<const char*>(
                                            bytes.data()),
                                        bytes.size());
            if (text == expected) {
                return true;
            }
        }
        return false;
    }

    static std::vector<std::byte>
    brotli_compress(std::span<const std::byte> input)
    {
        const size_t max_out = BrotliEncoderMaxCompressedSize(input.size());
        std::vector<uint8_t> out(max_out);
        size_t out_size = out.size();

        const int quality            = 4;
        const int lgwin              = 22;
        const BrotliEncoderMode mode = BROTLI_MODE_GENERIC;

        const auto* in_u8 = reinterpret_cast<const uint8_t*>(input.data());
        const bool ok     = BrotliEncoderCompress(quality, lgwin, mode,
                                                  input.size(), in_u8, &out_size,
                                                  out.data());
        if (!ok) {
            return {};
        }
        std::vector<std::byte> bytes(out_size);
        for (size_t i = 0; i < out_size; ++i) {
            bytes[i] = std::byte { out[i] };
        }
        return bytes;
    }

    TEST(C2paContainers, JxlBrobDispatchesExif)
    {
        std::vector<std::byte> exif_payload;
        append_u32be(&exif_payload, 0U);
        append_bytes(&exif_payload, "II");
        append_u16le(&exif_payload, 42U);
        append_u32le(&exif_payload, 8U);
        append_u16le(&exif_payload, 2U);
        append_u16le(&exif_payload, 0x010FU);
        append_u16le(&exif_payload, 2U);
        append_u32le(&exif_payload, 6U);
        append_u32le(&exif_payload, 38U);
        // Embedded XMP occupies the same scratch prefix later reused for ICC.
        std::vector<std::byte> embedded;
        append_bytes(&embedded, "http://ns.adobe.com/xap/1.0/");
        embedded.push_back(std::byte { 0U });
        append_bytes(
            &embedded,
            "<x:xmpmeta xmlns:x='adobe:ns:meta/'>"
            "<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
            "<r:Description xmlns:p='http://ns.adobe.com/xap/1.0/' "
            "p:Rating='4'/></r:RDF></x:xmpmeta>");
        append_u16le(&exif_payload, 0x8773U);
        append_u16le(&exif_payload, 7U);
        append_u32le(&exif_payload, 132U);
        append_u32le(&exif_payload,
                     44U + static_cast<uint32_t>(embedded.size()));
        append_u32le(&exif_payload, 0U);
        append_bytes(&exif_payload, "Canon");
        exif_payload.push_back(std::byte { 0x00 });
        exif_payload.insert(exif_payload.end(), embedded.begin(),
                            embedded.end());
        append_u32be(&exif_payload, 132U);
        exif_payload.insert(exif_payload.end(), 32U, std::byte { 0 });
        append_bytes(&exif_payload, "acsp");
        exif_payload.insert(exif_payload.end(), 92U, std::byte { 0 });

        const std::vector<std::byte> brotli = brotli_compress(exif_payload);
        ASSERT_FALSE(brotli.empty());

        std::vector<std::byte> brob_payload;
        append_fourcc(&brob_payload, fourcc('E', 'x', 'i', 'f'));
        brob_payload.insert(brob_payload.end(), brotli.begin(), brotli.end());

        std::vector<std::byte> jxl;
        append_u32be(&jxl, 12);
        append_fourcc(&jxl, fourcc('J', 'X', 'L', ' '));
        append_u32be(&jxl, 0x0D0A870A);
        append_bmff_box(&jxl, fourcc('b', 'r', 'o', 'b'), brob_payload);

        MetaStore store;
        std::array<ContainerBlockRef, 32> blocks {};
        std::array<ExifIfdRef, 16> ifds {};
        std::array<std::byte, 65536> payload {};
        std::array<uint32_t, 128> payload_parts {};
        SimpleMetaDecodeOptions options;
        options.exif.decode_embedded_containers = true;

        const SimpleMetaResult read = simple_meta_read(jxl, store, blocks, ifds,
                                                       payload, payload_parts,
                                                       options);
        EXPECT_EQ(read.scan.status, ScanStatus::Ok);
        EXPECT_EQ(read.exif.status, ExifDecodeStatus::Ok);
        EXPECT_GT(read.exif.entries_decoded, 0U);
        EXPECT_EQ(read.decompressed_bytes, exif_payload.size());
#    if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
        EXPECT_EQ(read.xmp.status, XmpDecodeStatus::Ok);
        EXPECT_EQ(read.xmp.entries_decoded, 1U);
#    endif
        bool saw_icc = false;
        for (const Entry& entry : store.entries()) {
            saw_icc |= entry.key.kind == MetaKeyKind::IccHeaderField;
        }
        EXPECT_TRUE(saw_icc);

        store.finalize();
        EXPECT_TRUE(store_has_exif_text_value(store, "ifd0", 0x010FU, "Canon"));
    }

    TEST(C2paContainers, JxlBrobDispatchesJumbf)
    {
        // brob(realtype=jumb) where the compressed bytes contain the *payload*
        // of a jumb box (i.e. nested boxes starting with jumd).
        const std::vector<std::byte> jumb_box = make_sample_jumbf_payload();
        ASSERT_GT(jumb_box.size(), 8U);

        const std::span<const std::byte> jumb_payload(jumb_box.data() + 8U,
                                                      jumb_box.size() - 8U);
        const std::vector<std::byte> brotli = brotli_compress(jumb_payload);
        ASSERT_FALSE(brotli.empty());

        std::vector<std::byte> brob_payload;
        append_fourcc(&brob_payload, fourcc('j', 'u', 'm', 'b'));
        brob_payload.insert(brob_payload.end(), brotli.begin(), brotli.end());

        std::vector<std::byte> jxl;
        append_u32be(&jxl, 12);
        append_fourcc(&jxl, fourcc('J', 'X', 'L', ' '));
        append_u32be(&jxl, 0x0D0A870A);
        append_bmff_box(&jxl, fourcc('b', 'r', 'o', 'b'), brob_payload);

        MetaStore store;
        std::array<ContainerBlockRef, 32> blocks {};
        std::array<ExifIfdRef, 16> ifds {};
        std::array<std::byte, 65536> payload {};
        std::array<uint32_t, 128> payload_parts {};
        SimpleMetaDecodeOptions options;

        const SimpleMetaResult read = simple_meta_read(jxl, store, blocks, ifds,
                                                       payload, payload_parts,
                                                       options);
        EXPECT_EQ(read.scan.status, ScanStatus::Ok);
        EXPECT_EQ(read.jumbf.status, JumbfDecodeStatus::Ok);

        store.finalize();
        EXPECT_TRUE(store_has_jumbf_field(store, "c2pa.detected"));
        EXPECT_TRUE(store_has_jumbf_cbor_key(store, "box.1.cbor.a"));
    }

#else

    TEST(C2paContainers, JxlBrobDispatchesExif)
    {
        GTEST_SKIP() << "Brotli decode+encode support is not enabled.";
    }

    TEST(C2paContainers, JxlBrobDispatchesJumbf)
    {
        GTEST_SKIP() << "Brotli decode+encode support is not enabled.";
    }

#endif


#if defined(OPENMETA_HAS_BROTLI) && OPENMETA_HAS_BROTLI                    \
    && defined(OPENMETA_HAS_BROTLI_ENCODER) && OPENMETA_HAS_BROTLI_ENCODER \
    && defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT

    TEST(C2paContainers, CompressedMetadataSharesLimitsAcrossBlocksAndRetries)
    {
        std::vector<std::byte> xml;
        append_bytes(
            &xml,
            "<x:xmpmeta xmlns:x='adobe:ns:meta/'>"
            "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
            "<rdf:Description xmlns:p='http://ns.adobe.com/xap/1.0/'"
            " p:CreatorTool='OpenMeta'/></rdf:RDF></x:xmpmeta>");
        const auto compressed = brotli_compress(xml);
        ASSERT_FALSE(compressed.empty());
        ASSERT_LT(compressed.size(), xml.size());
        std::vector<std::byte> brob;
        append_bytes(&brob, "xml ");
        brob.insert(brob.end(), compressed.begin(), compressed.end());
        std::vector<std::byte> jxl;
        append_u32be(&jxl, 12U);
        append_bytes(&jxl, "JXL ");
        append_u32be(&jxl, 0x0D0A870AU);
        append_bmff_box(&jxl, fourcc('b', 'r', 'o', 'b'), brob);
        const size_t single = jxl.size();
        append_bmff_box(&jxl, fourcc('b', 'r', 'o', 'b'), brob);
        std::vector<ContainerBlockRef> blocks(2U);
        std::vector<ExifIfdRef> ifds(4U);
        std::vector<std::byte> payload(xml.size());
        std::array<uint32_t, 4U> scratch {};
        SimpleMetaDecodeOptions options;
        options.payload.limits.max_total_decompressed_bytes = 2U * xml.size();
        MetaStore store;
        const auto exact = simple_meta_read(jxl, store, blocks, ifds, payload,
                                            scratch, options);
        EXPECT_EQ(exact.payload.status, PayloadStatus::Ok);
        EXPECT_EQ(exact.decompressed_bytes, 2U * xml.size());

        --options.payload.limits.max_total_decompressed_bytes;
        MetaStore limited;
        const auto over = simple_meta_read(jxl, limited, blocks, ifds, payload,
                                           scratch, options);
        EXPECT_EQ(over.payload.status, PayloadStatus::LimitExceeded);
        EXPECT_EQ(over.decompressed_bytes,
                  options.payload.limits.max_total_decompressed_bytes);

        jxl.resize(single);
        payload.resize(1U);
        MetaStore retried;
        const auto retry = simple_meta_read_growing(jxl, retried, blocks, ifds,
                                                    payload, scratch, options);
        EXPECT_EQ(retry.payload.status, PayloadStatus::LimitExceeded);
        EXPECT_EQ(retry.decode_passes, 2U);
        options.payload.limits.max_decompression_ratio = 1U;
        MetaStore capped;
        const auto ratio = simple_meta_read(jxl, capped, blocks, ifds, payload,
                                            scratch, options);
        EXPECT_EQ(ratio.payload.status, PayloadStatus::LimitExceeded);
        EXPECT_LE(ratio.payload.written, compressed.size());

        // A non-metadata box remains available for passthrough without inflating it.
        jxl[20] = std::byte { 'a' };
        MetaStore ignored;
        const auto other = simple_meta_read(jxl, ignored, blocks, ifds, payload,
                                            scratch, options);
        EXPECT_EQ(other.scan.written, 1U);
        EXPECT_EQ(other.payload.status, PayloadStatus::Ok);
        EXPECT_EQ(other.decompressed_bytes, 0U);
    }


    TEST(C2paContainers, JxlBrobDispatchesXmp)
    {
        const std::string xmp
            = "<x:xmpmeta xmlns:x='adobe:ns:meta/'>"
              "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
              "<rdf:Description "
              "xmlns:xmp='http://ns.adobe.com/xap/1.0/' "
              "xmp:CreatorTool='OpenMeta'/>"
              "</rdf:RDF>"
              "</x:xmpmeta>";

        const std::span<const std::byte> xmp_bytes(
            reinterpret_cast<const std::byte*>(xmp.data()), xmp.size());
        const std::vector<std::byte> brotli = brotli_compress(xmp_bytes);
        ASSERT_FALSE(brotli.empty());

        std::vector<std::byte> brob_payload;
        append_fourcc(&brob_payload, fourcc('x', 'm', 'l', ' '));
        brob_payload.insert(brob_payload.end(), brotli.begin(), brotli.end());

        std::vector<std::byte> jxl;
        append_u32be(&jxl, 12);
        append_fourcc(&jxl, fourcc('J', 'X', 'L', ' '));
        append_u32be(&jxl, 0x0D0A870A);
        append_bmff_box(&jxl, fourcc('b', 'r', 'o', 'b'), brob_payload);

        MetaStore store;
        std::array<ContainerBlockRef, 32> blocks {};
        std::array<ExifIfdRef, 16> ifds {};
        std::array<std::byte, 65536> payload {};
        std::array<uint32_t, 128> payload_parts {};
        SimpleMetaDecodeOptions options;

        const SimpleMetaResult read = simple_meta_read(jxl, store, blocks, ifds,
                                                       payload, payload_parts,
                                                       options);
        EXPECT_EQ(read.scan.status, ScanStatus::Ok);
        EXPECT_EQ(read.xmp.status, XmpDecodeStatus::Ok);
        EXPECT_GT(read.xmp.entries_decoded, 0U);
    }

#endif

}  // namespace
}  // namespace openmeta
