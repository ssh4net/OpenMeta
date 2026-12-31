// SPDX-License-Identifier: Apache-2.0

#include "../src/openmeta/jp2_metadata_internal.h"
#include "../src/openmeta/metadata_create_only_internal.h"
#include "../src/openmeta/metadata_creation_wire_internal.h"
#include "metadata_container_test_fixture.h"
#include "openmeta/container_scan.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace openmeta {
namespace {

    using Bytes = std::vector<std::byte>;

    TEST(MetadataCreationWireTest,
         Jp2RequiresUniqueUuidsAndCompleteUnselectedBoxes)
    {
        const auto box = [](Bytes* out, uint32_t type,
                            std::span<const std::byte> body) {
            for (const uint32_t value :
                 { static_cast<uint32_t>(body.size() + 8U), type }) {
                for (uint32_t i = 4; i > 0U; --i)
                    out->push_back(static_cast<std::byte>(
                        (value >> (8U * (i - 1U))) & 0xFFU));
            }
            out->insert(out->end(), body.begin(), body.end());
        };
        constexpr uint32_t uuid = fourcc('u', 'u', 'i', 'd');
        Bytes before;
        box(&before, fourcc('x', 'm', 'l', ' '),
            std::as_bytes(std::span("<geo/>", 6U)));
        box(&before, fourcc('j', 'p', '2', 'c'),
            std::as_bytes(std::span("pixels", 6U)));
        Bytes after = before;
        box(&after, uuid, detail::kJp2UuidExif);
        box(&after, uuid, detail::kJp2UuidXmp);
        ASSERT_TRUE(
            detail::verify_jp2_metadata_edit(before, after, true, true));
        EXPECT_FALSE(
            detail::verify_jp2_metadata_edit(before, after, true, false));
        EXPECT_FALSE(
            detail::verify_jp2_metadata_edit(before, before, true, false));
        for (size_t offset : { 9U, 24U }) {
            Bytes bad = after;
            bad[offset] ^= std::byte { 1U };
            EXPECT_FALSE(
                detail::verify_jp2_metadata_edit(before, bad, true, true));
        }
        Bytes duplicate = after;
        box(&duplicate, uuid, detail::kJp2UuidXmp);
        EXPECT_FALSE(
            detail::verify_jp2_metadata_edit(before, duplicate, true, true));
        EXPECT_FALSE(
            detail::verify_jp2_metadata_edit(duplicate, after, true, true));
        Bytes native = before;
        box(&native, fourcc('E', 'x', 'i', 'f'),
            std::as_bytes(std::span("old", 3U)));
        EXPECT_TRUE(
            detail::verify_jp2_metadata_edit(native, after, true, true));
        EXPECT_FALSE(
            detail::verify_jp2_metadata_edit(before, native, true, false));
        after.pop_back();
        EXPECT_FALSE(
            detail::verify_jp2_metadata_edit(before, after, true, true));
    }

    static void set_webp_riff_size(Bytes* webp)
    {
        const uint32_t riff_size = static_cast<uint32_t>(webp->size() - 8U);
        (*webp)[4U]              = static_cast<std::byte>(riff_size & 0xFFU);
        (*webp)[5U] = static_cast<std::byte>((riff_size >> 8U) & 0xFFU);
        (*webp)[6U] = static_cast<std::byte>((riff_size >> 16U) & 0xFFU);
        (*webp)[7U] = static_cast<std::byte>((riff_size >> 24U) & 0xFFU);
    }

    static void insert_webp_chunk_after_vp8x(Bytes* webp, uint32_t type,
                                             std::span<const std::byte> payload)
    {
        Bytes chunk;
        container_test::append_webp_chunk(&chunk, type, payload);
        webp->insert(webp->begin() + 30, chunk.begin(), chunk.end());
        if (type == fourcc('E', 'X', 'I', 'F')) {
            (*webp)[20U] |= std::byte { 0x08U };
        } else if (type == fourcc('X', 'M', 'P', ' ')) {
            (*webp)[20U] |= std::byte { 0x04U };
        }
        set_webp_riff_size(webp);
    }

    static void insert_png_chunk_before_iend(Bytes* png, uint32_t type,
                                             std::span<const std::byte> payload)
    {
        Bytes chunk;
        container_test::append_png_chunk(&chunk, type, payload);
        png->insert(png->end() - 12, chunk.begin(), chunk.end());
    }

    static size_t find_png_chunk(std::span<const std::byte> png, uint32_t type)
    {
        size_t offset = 8U;
        while (offset <= png.size() && png.size() - offset >= 12U) {
            const uint32_t data_size
                = (static_cast<uint32_t>(std::to_integer<uint8_t>(png[offset]))
                   << 24U)
                  | (static_cast<uint32_t>(
                         std::to_integer<uint8_t>(png[offset + 1U]))
                     << 16U)
                  | (static_cast<uint32_t>(
                         std::to_integer<uint8_t>(png[offset + 2U]))
                     << 8U)
                  | static_cast<uint32_t>(
                      std::to_integer<uint8_t>(png[offset + 3U]));
            const uint32_t chunk_type
                = (static_cast<uint32_t>(
                       std::to_integer<uint8_t>(png[offset + 4U]))
                   << 24U)
                  | (static_cast<uint32_t>(
                         std::to_integer<uint8_t>(png[offset + 5U]))
                     << 16U)
                  | (static_cast<uint32_t>(
                         std::to_integer<uint8_t>(png[offset + 6U]))
                     << 8U)
                  | static_cast<uint32_t>(
                      std::to_integer<uint8_t>(png[offset + 7U]));
            const uint64_t total = static_cast<uint64_t>(data_size) + 12U;
            if (total > static_cast<uint64_t>(png.size() - offset)) {
                return std::numeric_limits<size_t>::max();
            }
            if (chunk_type == type) {
                return offset;
            }
            offset += static_cast<size_t>(total);
        }
        return std::numeric_limits<size_t>::max();
    }

    static Bytes make_xmp_payload()
    {
        constexpr char kKeyword[] = "XML:com.adobe.xmp";
        Bytes payload;
        for (const char value : kKeyword) {
            payload.push_back(static_cast<std::byte>(value));
        }
        payload.push_back(std::byte { 'x' });
        return payload;
    }

    TEST(MetadataCreationWireTest,
         PngAllowsSelectedExifAndPreservesCaBXAndUnchangedChunks)
    {
        constexpr std::array<std::byte, 5U> kCabx = {
            std::byte { 's' }, std::byte { 'i' }, std::byte { 'g' },
            std::byte { 'n' }, std::byte { 'd' },
        };
        constexpr std::array<std::byte, 4U> kExif = {
            std::byte { 'e' },
            std::byte { 'x' },
            std::byte { 'i' },
            std::byte { 'f' },
        };
        Bytes before = container_test::make_png_fixture();
        insert_png_chunk_before_iend(&before, fourcc('c', 'a', 'B', 'X'),
                                     kCabx);

        Bytes after = before;
        insert_png_chunk_before_iend(&after, fourcc('e', 'X', 'I', 'f'), kExif);
        EXPECT_TRUE(
            detail::verify_png_metadata_edit(before, after, true, false));

        Bytes dropped_cabx = container_test::make_png_fixture();
        insert_png_chunk_before_iend(&dropped_cabx, fourcc('e', 'X', 'I', 'f'),
                                     kExif);
        EXPECT_FALSE(detail::verify_png_metadata_edit(before, dropped_cabx,
                                                      true, false));

        Bytes changed_text = after;
        changed_text[75U]  = std::byte { 'K' };
        EXPECT_FALSE(detail::verify_png_metadata_edit(before, changed_text,
                                                      true, false));
    }

    TEST(MetadataCreationWireTest,
         PngChangedCarriersRequireOneOutputAndPreserveInactiveXmp)
    {
        constexpr std::array<std::byte, 4U> kExif = {
            std::byte { 'e' },
            std::byte { 'x' },
            std::byte { 'i' },
            std::byte { 'f' },
        };
        Bytes before    = container_test::make_png_fixture();
        const Bytes xmp = make_xmp_payload();
        insert_png_chunk_before_iend(&before, fourcc('i', 'T', 'X', 't'), xmp);

        Bytes after = before;
        insert_png_chunk_before_iend(&after, fourcc('e', 'X', 'I', 'f'), kExif);
        EXPECT_TRUE(
            detail::verify_png_metadata_edit(before, after, true, false));

        const size_t xmp_offset = find_png_chunk(after,
                                                 fourcc('i', 'T', 'X', 't'));
        ASSERT_NE(xmp_offset, std::numeric_limits<size_t>::max());
        Bytes changed_xmp                  = after;
        changed_xmp[xmp_offset + 8U + 18U] = std::byte { 'y' };
        EXPECT_FALSE(
            detail::verify_png_metadata_edit(before, changed_xmp, true, false));

        EXPECT_FALSE(
            detail::verify_png_metadata_edit(before, before, true, false));
        Bytes duplicate = after;
        insert_png_chunk_before_iend(&duplicate, fourcc('e', 'X', 'I', 'f'),
                                     kExif);
        EXPECT_FALSE(
            detail::verify_png_metadata_edit(before, duplicate, true, false));

        Bytes xmp_only = container_test::make_png_fixture();
        insert_png_chunk_before_iend(&xmp_only, fourcc('i', 'T', 'X', 't'),
                                     xmp);
        EXPECT_TRUE(
            detail::verify_png_metadata_edit(container_test::make_png_fixture(),
                                             xmp_only, false, true));
    }

    TEST(MetadataCreationWireTest,
         WebpAllowsSelectedCarriersAndKeepsUnrelatedWireBytes)
    {
        constexpr std::array<std::byte, 4U> kExif = {
            std::byte { 'e' },
            std::byte { 'x' },
            std::byte { 'i' },
            std::byte { 'f' },
        };
        constexpr std::array<std::byte, 4U> kXmp = {
            std::byte { 'x' },
            std::byte { 'm' },
            std::byte { 'p' },
            std::byte { '!' },
        };
        Bytes before = container_test::make_webp_fixture();
        Bytes after  = before;
        insert_webp_chunk_after_vp8x(&after, fourcc('E', 'X', 'I', 'F'), kExif);
        EXPECT_TRUE(
            detail::verify_webp_metadata_edit(before, after, true, false));

        Bytes xmp_after = before;
        insert_webp_chunk_after_vp8x(&xmp_after, fourcc('X', 'M', 'P', ' '),
                                     kXmp);
        EXPECT_TRUE(
            detail::verify_webp_metadata_edit(before, xmp_after, false, true));

        Bytes changed_free = after;
        changed_free[62U]  = std::byte { 'N' };
        EXPECT_FALSE(detail::verify_webp_metadata_edit(before, changed_free,
                                                       true, false));

        Bytes changed_padding = after;
        changed_padding[53U]  = std::byte { 1U };
        EXPECT_FALSE(detail::verify_webp_metadata_edit(before, changed_padding,
                                                       true, false));

        Bytes changed_icc_flag = after;
        changed_icc_flag[20U] ^= std::byte { 0x20U };
        EXPECT_FALSE(detail::verify_webp_metadata_edit(before, changed_icc_flag,
                                                       true, false));
    }

    TEST(MetadataCreationWireTest, VerifiesHeaderForBareFrame)
    {
        Bytes extended = container_test::make_webp_fixture();
        extended.resize(30U);
        extended[20] = std::byte {};
        Bytes simple(extended.begin(), extended.begin() + 12);
        for (Bytes* webp : { &simple, &extended }) {
            container_test::append_webp_chunk(webp, fourcc('V', 'P', '8', 'L'),
                                              container_test::kWebpVp8l);
            set_webp_riff_size(webp);
        }
        const std::array exif { std::byte { 1U } };
        insert_webp_chunk_after_vp8x(&extended, fourcc('E', 'X', 'I', 'F'),
                                     exif);
        ASSERT_TRUE(
            detail::verify_webp_metadata_edit(simple, extended, true, false));
        for (const size_t position : { 20U, 22U, 24U, 27U }) {
            Bytes invalid = extended;
            invalid[position] ^= std::byte { 0x10U };
            EXPECT_FALSE(detail::verify_webp_metadata_edit(simple, invalid,
                                                           true, false));
        }
    }

    TEST(MetadataCreationWireTest, WebpPreservesInactiveXmpAndAnimationChunks)
    {
        constexpr std::array<std::byte, 4U> kExif = {
            std::byte { 'e' },
            std::byte { 'x' },
            std::byte { 'i' },
            std::byte { 'f' },
        };
        constexpr std::array<std::byte, 4U> kXmp = {
            std::byte { 'x' },
            std::byte { 'm' },
            std::byte { 'p' },
            std::byte { '!' },
        };
        constexpr std::array<std::byte, 4U> kAnimation = {
            std::byte { 'a' },
            std::byte { 'n' },
            std::byte { 'i' },
            std::byte { 'm' },
        };
        Bytes before = container_test::make_webp_fixture();
        before[20U] |= std::byte { 0x02U };
        insert_webp_chunk_after_vp8x(&before, fourcc('X', 'M', 'P', ' '), kXmp);
        insert_webp_chunk_after_vp8x(&before, fourcc('A', 'N', 'I', 'M'),
                                     kAnimation);
        Bytes after = before;
        insert_webp_chunk_after_vp8x(&after, fourcc('E', 'X', 'I', 'F'), kExif);
        EXPECT_TRUE(
            detail::verify_webp_metadata_edit(before, after, true, false));

        Bytes changed_xmp = after;
        changed_xmp[62U]  = std::byte { 'Y' };
        EXPECT_FALSE(detail::verify_webp_metadata_edit(before, changed_xmp,
                                                       true, false));

        Bytes changed_animation = after;
        changed_animation[50U]  = std::byte { 'A' };
        set_webp_riff_size(&changed_animation);
        EXPECT_FALSE(detail::verify_webp_metadata_edit(before,
                                                       changed_animation, true,
                                                       false));
    }

    TEST(MetadataCreationWireTest,
         WebpChangedCarriersRequireOneOutputAndValidExistingVp8x)
    {
        constexpr std::array<std::byte, 4U> kExif = {
            std::byte { 'e' },
            std::byte { 'x' },
            std::byte { 'i' },
            std::byte { 'f' },
        };
        const Bytes base = container_test::make_webp_fixture();
        EXPECT_FALSE(
            detail::verify_webp_metadata_edit(base, base, true, false));

        Bytes one = base;
        insert_webp_chunk_after_vp8x(&one, fourcc('E', 'X', 'I', 'F'), kExif);
        Bytes duplicate = one;
        insert_webp_chunk_after_vp8x(&duplicate, fourcc('E', 'X', 'I', 'F'),
                                     kExif);
        EXPECT_FALSE(
            detail::verify_webp_metadata_edit(base, duplicate, true, false));

        Bytes duplicate_input = duplicate;
        EXPECT_FALSE(detail::verify_webp_metadata_edit(duplicate_input, one,
                                                       true, false));

        Bytes truncated = one;
        truncated.pop_back();
        EXPECT_FALSE(
            detail::verify_webp_metadata_edit(base, truncated, true, false));
        EXPECT_FALSE(
            detail::verify_webp_metadata_edit(truncated, one, true, false));

        Bytes no_vp8x = base;
        no_vp8x[12U]  = std::byte { 'F' };
        no_vp8x[13U]  = std::byte { 'R' };
        no_vp8x[14U]  = std::byte { 'E' };
        no_vp8x[15U]  = std::byte { 'E' };
        set_webp_riff_size(&no_vp8x);
        EXPECT_FALSE(
            detail::verify_webp_metadata_edit(no_vp8x, one, true, false));
    }

}  // namespace
}  // namespace openmeta
