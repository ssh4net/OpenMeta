// SPDX-License-Identifier: Apache-2.0

#include "../src/openmeta/image_quick_info_internal.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace openmeta::quick_internal {
namespace {

    using Bytes = std::vector<std::byte>;

    struct HeaderResult final {
        bool ok                = false;
        QuickInfoStatus status = QuickInfoStatus::Ok;
        ImageDimensions dimensions;
        ExifRange exif;
    };

    static void append_u16be(Bytes* bytes, uint16_t value)
    {
        bytes->push_back(std::byte { static_cast<uint8_t>(value >> 8U) });
        bytes->push_back(std::byte { static_cast<uint8_t>(value) });
    }

    static void append_u32be(Bytes* bytes, uint32_t value)
    {
        bytes->push_back(std::byte { static_cast<uint8_t>(value >> 24U) });
        bytes->push_back(std::byte { static_cast<uint8_t>(value >> 16U) });
        bytes->push_back(std::byte { static_cast<uint8_t>(value >> 8U) });
        bytes->push_back(std::byte { static_cast<uint8_t>(value) });
    }

    static void append_u32le(Bytes* bytes, uint32_t value)
    {
        bytes->push_back(std::byte { static_cast<uint8_t>(value) });
        bytes->push_back(std::byte { static_cast<uint8_t>(value >> 8U) });
        bytes->push_back(std::byte { static_cast<uint8_t>(value >> 16U) });
        bytes->push_back(std::byte { static_cast<uint8_t>(value >> 24U) });
    }

    static void append_tag(Bytes* bytes, uint32_t type)
    {
        append_u32be(bytes, type);
    }

    static Bytes make_tiff()
    {
        return { std::byte { 'I' }, std::byte { 'I' }, std::byte { 0x2AU },
                 std::byte { 0U },  std::byte { 8U },  std::byte { 0U },
                 std::byte { 0U },  std::byte { 0U },  std::byte { 0U },
                 std::byte { 0U } };
    }

    static void append_png_chunk(Bytes* bytes, uint32_t type,
                                 std::span<const std::byte> payload)
    {
        append_u32be(bytes, static_cast<uint32_t>(payload.size()));
        append_tag(bytes, type);
        bytes->insert(bytes->end(), payload.begin(), payload.end());
        append_u32be(bytes, 0U);
    }

    static HeaderResult inspect(std::span<const std::byte> bytes,
                                ContainerFormat format, bool check_dimensions,
                                bool find_exif)
    {
        const RandomAccessSource source = make_memory_random_access_source(
            bytes);
        RandomAccessReadState input;
        Reader reader {
            make_random_access_source_range(source), {}, &input, {}, {}
        };
        HeaderResult result;
        result.ok     = read_quick_header(reader, format, check_dimensions,
                                          find_exif, result.dimensions,
                                          result.exif);
        result.status = reader.status;
        return result;
    }

    static Bytes make_jpeg()
    {
        const Bytes tiff = make_tiff();
        Bytes jpeg { std::byte { 0xFFU }, std::byte { 0xD8U },
                     std::byte { 0xFFU }, std::byte { 0xE1U } };
        append_u16be(&jpeg, static_cast<uint16_t>(2U + 6U + tiff.size()));
        jpeg.insert(jpeg.end(),
                    { std::byte { 'E' }, std::byte { 'x' }, std::byte { 'i' },
                      std::byte { 'f' }, std::byte { 0U }, std::byte { 0U } });
        jpeg.insert(jpeg.end(), tiff.begin(), tiff.end());
        jpeg.insert(jpeg.end(), { std::byte { 0xFFU }, std::byte { 0xC0U } });
        append_u16be(&jpeg, 11U);
        jpeg.insert(jpeg.end(),
                    { std::byte { 8U }, std::byte { 1U }, std::byte { 44U },
                      std::byte { 2U }, std::byte { 128U }, std::byte { 1U },
                      std::byte { 1U }, std::byte { 0x11U },
                      std::byte { 0U } });
        jpeg.insert(jpeg.end(), { std::byte { 0xFFU }, std::byte { 0xDAU } });
        append_u16be(&jpeg, 8U);
        jpeg.insert(jpeg.end(), { std::byte { 1U }, std::byte { 1U },
                                  std::byte { 0U }, std::byte { 0U },
                                  std::byte { 0x3FU }, std::byte { 0U } });
        return jpeg;
    }

    static Bytes make_png(std::span<const std::byte> exif_payload)
    {
        Bytes png { std::byte { 0x89U }, std::byte { 'P' },
                    std::byte { 'N' },   std::byte { 'G' },
                    std::byte { 0x0DU }, std::byte { 0x0AU },
                    std::byte { 0x1AU }, std::byte { 0x0AU } };
        Bytes ihdr;
        append_u32be(&ihdr, 640U);
        append_u32be(&ihdr, 300U);
        ihdr.insert(ihdr.end(),
                    { std::byte { 8U }, std::byte { 2U }, std::byte { 0U },
                      std::byte { 0U }, std::byte { 0U } });
        append_png_chunk(&png, fourcc('I', 'H', 'D', 'R'), ihdr);
        append_png_chunk(&png, fourcc('I', 'D', 'A', 'T'), {});
        append_png_chunk(&png, fourcc('e', 'X', 'I', 'f'), exif_payload);
        append_png_chunk(&png, fourcc('I', 'E', 'N', 'D'), {});
        return png;
    }

    static Bytes make_webp(std::span<const std::byte> exif_payload)
    {
        Bytes webp { std::byte { 'R' }, std::byte { 'I' }, std::byte { 'F' },
                     std::byte { 'F' }, std::byte { 0U },  std::byte { 0U },
                     std::byte { 0U },  std::byte { 0U },  std::byte { 'W' },
                     std::byte { 'E' }, std::byte { 'B' }, std::byte { 'P' },
                     std::byte { 'V' }, std::byte { 'P' }, std::byte { '8' },
                     std::byte { 'X' } };
        append_u32le(&webp, 10U);
        webp.insert(webp.end(), { std::byte { 0U }, std::byte { 0U },
                                  std::byte { 0U }, std::byte { 0U },
                                  std::byte { 0x7FU }, std::byte { 0x02U },
                                  std::byte { 0U }, std::byte { 0x2BU },
                                  std::byte { 0x01U }, std::byte { 0U } });
        webp.insert(webp.end(), { std::byte { 'E' }, std::byte { 'X' },
                                  std::byte { 'I' }, std::byte { 'F' } });
        append_u32le(&webp, static_cast<uint32_t>(exif_payload.size()));
        webp.insert(webp.end(), exif_payload.begin(), exif_payload.end());
        if ((exif_payload.size() & 1U) != 0U) {
            webp.push_back(std::byte { 0U });
        }
        const uint32_t riff_size = static_cast<uint32_t>(webp.size() - 8U);
        webp[4U] = std::byte { static_cast<uint8_t>(riff_size) };
        webp[5U] = std::byte { static_cast<uint8_t>(riff_size >> 8U) };
        webp[6U] = std::byte { static_cast<uint8_t>(riff_size >> 16U) };
        webp[7U] = std::byte { static_cast<uint8_t>(riff_size >> 24U) };
        return webp;
    }

    static Bytes make_psd(std::span<const std::byte> exif_payload)
    {
        Bytes resource { std::byte { '8' }, std::byte { 'B' },
                         std::byte { 'I' }, std::byte { 'M' } };
        append_u16be(&resource, 0x0422U);
        resource.insert(resource.end(), { std::byte { 0U }, std::byte { 0U } });
        append_u32be(&resource, static_cast<uint32_t>(exif_payload.size()));
        resource.insert(resource.end(), exif_payload.begin(),
                        exif_payload.end());
        if ((exif_payload.size() & 1U) != 0U) {
            resource.push_back(std::byte { 0U });
        }

        Bytes psd { std::byte { '8' }, std::byte { 'B' }, std::byte { 'P' },
                    std::byte { 'S' } };
        append_u16be(&psd, 1U);
        psd.insert(psd.end(), 6U, std::byte { 0U });
        append_u16be(&psd, 3U);
        append_u32be(&psd, 300U);
        append_u32be(&psd, 640U);
        append_u16be(&psd, 8U);
        append_u16be(&psd, 3U);
        append_u32be(&psd, 0U);
        append_u32be(&psd, static_cast<uint32_t>(resource.size()));
        psd.insert(psd.end(), resource.begin(), resource.end());
        return psd;
    }

    static Bytes make_jp2()
    {
        Bytes jp2;
        append_u32be(&jp2, 12U);
        append_tag(&jp2, fourcc('j', 'P', ' ', ' '));
        append_u32be(&jp2, 0x0D0A870AU);
        append_u32be(&jp2, 30U);
        append_tag(&jp2, fourcc('j', 'p', '2', 'h'));
        append_u32be(&jp2, 22U);
        append_tag(&jp2, fourcc('i', 'h', 'd', 'r'));
        append_u32be(&jp2, 300U);
        append_u32be(&jp2, 640U);
        append_u16be(&jp2, 3U);
        jp2.insert(jp2.end(), { std::byte { 7U }, std::byte { 7U },
                                std::byte { 0U }, std::byte { 0U } });
        return jp2;
    }

    TEST(QuickHeaders, JpegFindsExifAndChecksStoredDimensions)
    {
        const Bytes jpeg          = make_jpeg();
        const HeaderResult result = inspect(jpeg, ContainerFormat::Jpeg, true,
                                            true);
        ASSERT_TRUE(result.ok);
        EXPECT_EQ(result.dimensions.width, 640U);
        EXPECT_EQ(result.dimensions.height, 300U);
        EXPECT_EQ(result.exif.offset, 12U);
        EXPECT_EQ(result.exif.size, 10U);
    }

    TEST(QuickHeaders, JpegRejectsBadFrameAndDeclaredExif)
    {
        Bytes jpeg          = make_jpeg();
        jpeg[23U]           = std::byte { 0xD0U };
        HeaderResult result = inspect(jpeg, ContainerFormat::Jpeg, true, true);
        EXPECT_FALSE(result.ok);
        EXPECT_EQ(result.status, QuickInfoStatus::Malformed);

        jpeg      = make_jpeg();
        jpeg[26U] = std::byte { 0U };
        result    = inspect(jpeg, ContainerFormat::Jpeg, true, false);
        EXPECT_FALSE(result.ok);
        EXPECT_EQ(result.status, QuickInfoStatus::Malformed);

        jpeg      = make_jpeg();
        jpeg[33U] = std::byte { 0U };
        result    = inspect(jpeg, ContainerFormat::Jpeg, true, false);
        EXPECT_FALSE(result.ok);
        EXPECT_EQ(result.status, QuickInfoStatus::Malformed);

        jpeg     = make_jpeg();
        jpeg[5U] = std::byte { 8U };
        result   = inspect(jpeg, ContainerFormat::Jpeg, true, true);
        EXPECT_FALSE(result.ok);
        EXPECT_EQ(result.status, QuickInfoStatus::Malformed);

        jpeg      = make_jpeg();
        jpeg[12U] = std::byte { 'X' };
        result    = inspect(jpeg, ContainerFormat::Jpeg, true, true);
        EXPECT_FALSE(result.ok);
        EXPECT_EQ(result.status, QuickInfoStatus::Malformed);
        result = inspect(jpeg, ContainerFormat::Jpeg, true, false);
        EXPECT_TRUE(result.ok);
        EXPECT_EQ(result.dimensions.width, 640U);
    }

    TEST(QuickHeaders, JpegBoundsFillAndMarkerWork)
    {
        Bytes jpeg { std::byte { 0xFFU }, std::byte { 0xD8U } };
        jpeg.insert(jpeg.end(), 300U, std::byte { 0xFFU });
        const HeaderResult result = inspect(jpeg, ContainerFormat::Jpeg, true,
                                            false);
        EXPECT_FALSE(result.ok);
        EXPECT_EQ(result.status, QuickInfoStatus::LimitExceeded);
    }

    TEST(QuickHeaders, PngFindsExifAfterImageData)
    {
        const Bytes tiff          = make_tiff();
        const Bytes png           = make_png(tiff);
        const HeaderResult result = inspect(png, ContainerFormat::Png, true,
                                            true);
        ASSERT_TRUE(result.ok);
        EXPECT_EQ(result.dimensions.width, 640U);
        EXPECT_EQ(result.dimensions.height, 300U);
        EXPECT_EQ(result.exif.size, tiff.size());
        EXPECT_EQ(result.exif.offset, 53U);
    }

    TEST(QuickHeaders, HeaderOnlyIgnoresBadExifPayload)
    {
        const Bytes bad_tiff { std::byte { 'I' }, std::byte { 'I' },
                               std::byte { 0U },  std::byte { 0U },
                               std::byte { 0U },  std::byte { 0U },
                               std::byte { 0U },  std::byte { 0U } };
        const Bytes png     = make_png(bad_tiff);
        HeaderResult result = inspect(png, ContainerFormat::Png, true, true);
        EXPECT_FALSE(result.ok);
        EXPECT_EQ(result.status, QuickInfoStatus::Malformed);
        result = inspect(png, ContainerFormat::Png, true, false);
        EXPECT_TRUE(result.ok);
        EXPECT_EQ(result.dimensions.width, 640U);
    }

    TEST(QuickHeaders, WebpFindsExifAndCanvasDimensions)
    {
        const Bytes tiff          = make_tiff();
        const Bytes webp          = make_webp(tiff);
        const HeaderResult result = inspect(webp, ContainerFormat::Webp, true,
                                            true);
        ASSERT_TRUE(result.ok);
        EXPECT_EQ(result.dimensions.width, 640U);
        EXPECT_EQ(result.dimensions.height, 300U);
        EXPECT_EQ(result.exif.size, tiff.size());
    }

    TEST(QuickHeaders, WebpHeaderOnlySkipsMalformedExif)
    {
        const Bytes bad_tiff { std::byte { 'I' }, std::byte { 'I' },
                               std::byte { 0U },  std::byte { 0U },
                               std::byte { 0U },  std::byte { 0U },
                               std::byte { 0U },  std::byte { 0U } };
        const Bytes webp    = make_webp(bad_tiff);
        HeaderResult result = inspect(webp, ContainerFormat::Webp, true, true);
        EXPECT_FALSE(result.ok);
        EXPECT_EQ(result.status, QuickInfoStatus::Malformed);
        result = inspect(webp, ContainerFormat::Webp, true, false);
        EXPECT_TRUE(result.ok);
        EXPECT_EQ(result.dimensions.width, 640U);
    }

    TEST(QuickHeaders, PsdFindsExifAndStoredDimensions)
    {
        const Bytes tiff          = make_tiff();
        const Bytes psd           = make_psd(tiff);
        const HeaderResult result = inspect(psd, ContainerFormat::Psd, true,
                                            true);
        ASSERT_TRUE(result.ok);
        EXPECT_EQ(result.dimensions.width, 640U);
        EXPECT_EQ(result.dimensions.height, 300U);
        EXPECT_EQ(result.exif.size, tiff.size());
    }

    TEST(QuickHeaders, Jp2ReadsBoxedCanvasDimensions)
    {
        const Bytes jp2           = make_jp2();
        const HeaderResult result = inspect(jp2, ContainerFormat::Jp2, true,
                                            true);
        ASSERT_TRUE(result.ok);
        EXPECT_EQ(result.dimensions.width, 640U);
        EXPECT_EQ(result.dimensions.height, 300U);
        EXPECT_EQ(result.exif.size, 0U);
    }

}  // namespace
}  // namespace openmeta::quick_internal
