// SPDX-License-Identifier: Apache-2.0

#include "openmeta/image_quick_info.h"

#include "../src/openmeta/crt_file_compat.h"
#include "metadata_container_test_fixture.h"
#include "public_metadata_fixtures.h"

#include <gtest/gtest.h>

#if defined(OPENMETA_HAS_BROTLI_ENCODER) && OPENMETA_HAS_BROTLI_ENCODER \
    && OPENMETA_HAS_BROTLI
#    include <brotli/encode.h>
#endif

#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace openmeta {
namespace {

    namespace fixture = test_fixture::detail;
    using Fields      = QuickInfoFields;

    static RandomAccessSourceRange memory_range(std::span<const std::byte> bytes)
    {
        return make_random_access_source_range(
            make_memory_random_access_source(bytes));
    }

    static void entry(std::vector<std::byte>& out, uint16_t tag, uint16_t type,
                      uint32_t value)
    {
        fixture::append_u16le(&out, tag);
        fixture::append_u16le(&out, type);
        fixture::append_u32le(&out, 1U);
        fixture::append_u32le(&out, value);
    }

    static std::vector<std::byte> tiff_dimensions(uint32_t width,
                                                  uint32_t height)
    {
        std::vector<std::byte> bytes;
        fixture::append_ascii(&bytes, "II");
        fixture::append_u16le(&bytes, 42U);
        fixture::append_u32le(&bytes, 8U);
        fixture::append_u16le(&bytes, 2U);
        entry(bytes, 0x0112U, 3U, 6U);
        entry(bytes, 0x8769U, 4U, 38U);
        fixture::append_u32le(&bytes, 0U);
        fixture::append_u16le(&bytes, 3U);
        entry(bytes, 0x920aU, 5U, 80U);
        entry(bytes, 0xa002U, 4U, width);
        entry(bytes, 0xa003U, 4U, height);
        fixture::append_u32le(&bytes, 0U);
        fixture::append_u32le(&bytes, 350U);
        fixture::append_u32le(&bytes, 10U);
        return bytes;
    }

    static std::vector<std::byte> jpeg(std::span<const std::byte> tiff)
    {
        std::vector<std::byte> bytes;
        fixture::append_u16be(&bytes, 0xffd8U);
        if (!tiff.empty()) {
            std::vector<std::byte> app1;
            fixture::append_ascii(&app1, "Exif");
            fixture::append_u16be(&app1, 0U);
            container_test::append_bytes(&app1, tiff);
            fixture::append_jpeg_segment(&bytes, 0xffe1U, app1);
        }
        constexpr uint8_t frame[] = { 8, 1, 0xe0, 2, 0x80, 1, 1, 0x11, 0 };
        constexpr uint8_t scan[]  = { 1, 1, 0, 0, 63, 0 };
        fixture::append_jpeg_segment(&bytes, 0xffc0U,
                                     std::as_bytes(std::span(frame)));
        fixture::append_jpeg_segment(&bytes, 0xffdaU,
                                     std::as_bytes(std::span(scan)));
        fixture::append_u16be(&bytes, 0xffd9U);
        return bytes;
    }

    TEST(ImageQuickInfo, DistinguishesDraftStoredAndRotatedSizes)
    {
        QuickInfoOptions options;
        options.fields = Fields::Dimensions | Fields::Orientation
                         | Fields::FocalLength;
        const auto bytes = jpeg(tiff_dimensions(6000U, 4000U));
        const auto draft = read_image_quick_info(memory_range(bytes), options);
        ASSERT_TRUE(draft.ok());
        EXPECT_EQ(draft.format, ContainerFormat::Jpeg);
        EXPECT_EQ(draft.info.present, options.fields);
        EXPECT_EQ(draft.info.focal_length.numerator, 350U);
        EXPECT_EQ(draft.info.focal_length.denominator, 10U);
        EXPECT_EQ(draft.info.orientation, 6U);
        EXPECT_EQ(draft.info.dimensions().width, 6000U);
        EXPECT_FALSE(draft.info.header_dimensions.valid());
        EXPECT_EQ(draft.header_check, QuickHeaderCheck::NotRequested);

        options.mode       = QuickInfoMode::CheckHeader;
        const auto checked = read_image_quick_info(memory_range(bytes),
                                                   options);
        ASSERT_TRUE(checked.ok());
        EXPECT_EQ(checked.header_check, QuickHeaderCheck::Mismatch);
        EXPECT_EQ(checked.info.exif_dimensions.height, 4000U);
        EXPECT_EQ(checked.info.dimensions().width, 640U);
        EXPECT_EQ(checked.info.dimensions().height, 480U);
        const auto same = jpeg(tiff_dimensions(640U, 480U));
        EXPECT_EQ(
            read_image_quick_info(memory_range(same), options).header_check,
            QuickHeaderCheck::Match);

        options.mode      = QuickInfoMode::HeaderOnly;
        const auto header = read_image_quick_info(memory_range(bytes), options);
        ASSERT_TRUE(header.ok());
        EXPECT_EQ(header.info.present, Fields::Dimensions);
        EXPECT_EQ(header.header_check, QuickHeaderCheck::HeaderOnly);
        EXPECT_FALSE(header.info.exif_dimensions.valid());
        EXPECT_EQ(header.info.dimensions().width, 640U);
    }

    TEST(ImageQuickInfo, MissingAndMalformedExifRemainDistinct)
    {
        const auto bare  = jpeg({});
        const auto draft = read_image_quick_info(memory_range(bare));
        ASSERT_TRUE(draft.ok());
        EXPECT_EQ(draft.info.present, Fields::None);
        QuickInfoOptions opts;
        opts.mode = QuickInfoMode::CheckHeader;
        EXPECT_EQ(read_image_quick_info(memory_range(bare), opts).header_check,
                  QuickHeaderCheck::HeaderOnly);

        // An offset into the next JPEG segment is outside the TIFF carrier.
        auto tiff = tiff_dimensions(640U, 480U);
        fixture::write_u32le(&tiff, 48U, static_cast<uint32_t>(tiff.size()));
        const auto bad    = jpeg(tiff);
        const auto failed = read_image_quick_info(memory_range(bad), opts);
        EXPECT_EQ(failed.status, QuickInfoStatus::Malformed);
        EXPECT_EQ(failed.info.present, Fields::None);
        EXPECT_FALSE(failed.info.header_dimensions.valid());
        opts.fields = Fields::Dimensions;
        EXPECT_EQ(read_image_quick_info(memory_range(bad), opts).header_check,
                  QuickHeaderCheck::Match);
        opts.mode = QuickInfoMode::HeaderOnly;
        EXPECT_TRUE(read_image_quick_info(memory_range(bad), opts).ok());
    }

    struct Probe final {
        std::span<const std::byte> bytes;
        uint64_t furthest       = 0U;
        uint32_t calls          = 0U;
        RandomAccessIoCode code = RandomAccessIoCode::Ok;
    };

    static RandomAccessIoResult read_probe(void* context, uint64_t offset,
                                           std::span<std::byte> dest) noexcept
    {
        Probe& probe = *static_cast<Probe*>(context);
        ++probe.calls;
        if (probe.code != RandomAccessIoCode::Ok) {
            return { probe.code, 0U };
        }
        if (offset > probe.bytes.size()
            || dest.size() > probe.bytes.size() - offset) {
            return { RandomAccessIoCode::IoError, 0U };
        }
        if (offset + dest.size() > probe.furthest) {
            probe.furthest = offset + dest.size();
        }
        std::memcpy(dest.data(),
                    probe.bytes.data() + static_cast<size_t>(offset),
                    dest.size());
        return { RandomAccessIoCode::Ok, dest.size() };
    }

    TEST(ImageQuickInfo, ReusesWindowWithinSubrangeAndEnforcesCumulativeLimits)
    {
        const auto header = jpeg(tiff_dimensions(640U, 480U));
        std::vector<std::byte> data(23U);
        container_test::append_bytes(&data, header);
        Probe probe { data };
        const auto source = make_callback_random_access_source(1ULL << 34U,
                                                               &probe,
                                                               read_probe);
        const auto range  = make_random_access_source_range(source, 23U,
                                                            source.size - 23U);
        QuickInfoOptions opts;
        opts.fields                 = Fields::FocalLength;
        opts.limits.max_total_bytes = header.size();
        opts.limits.max_requests    = 1U;
        std::array<std::byte, 1024> window;
        QuickInfoScratch scratch;
        scratch.read_window = window;
        const auto one      = read_image_quick_info(range, opts, scratch);
        ASSERT_TRUE(one.ok());
        EXPECT_EQ(one.info.present, Fields::FocalLength);
        EXPECT_EQ(one.info.focal_length.numerator, 350U);
        EXPECT_EQ(one.input.requests_issued, 1U);
        EXPECT_EQ(one.input.bytes_requested, header.size());
        EXPECT_EQ(probe.furthest, data.size());

        opts.limits.max_total_bytes = 32U;
        const auto limited = read_image_quick_info(range, opts, scratch);
        EXPECT_EQ(limited.status, QuickInfoStatus::LimitExceeded);
        EXPECT_EQ(limited.input.requests_issued, 1U);
        EXPECT_EQ(limited.input.bytes_requested, 32U);
        EXPECT_EQ(limited.info.present, Fields::None);
        probe.code           = RandomAccessIoCode::Cancelled;
        const auto cancelled = read_image_quick_info(range, opts, scratch);
        EXPECT_EQ(cancelled.status, QuickInfoStatus::IoError);
        EXPECT_EQ(cancelled.input.code, RandomAccessReadCode::Cancelled);
        EXPECT_EQ(probe.calls, 3U);
        EXPECT_EQ(one.info.focal_length.numerator, 350U);
    }

    TEST(ImageQuickInfo, SelectsCameraFieldsAcrossCarriers)
    {
        using namespace test_fixture;
        auto heic = avif_with_exif();
        fixture::write_u32be(&heic, 8U, fourcc('h', 'e', 'i', 'c'));
        const auto tiff = tiff_with_nikon_makernote();
        std::vector<std::byte> mrw;
        fixture::append_u32be(&mrw, fourcc('\0', 'M', 'R', 'M'));
        fixture::append_u32be(&mrw, static_cast<uint32_t>(8U + tiff.size()));
        fixture::append_u32be(&mrw, fourcc('\0', 'T', 'T', 'W'));
        fixture::append_u32be(&mrw, static_cast<uint32_t>(tiff.size()));
        container_test::append_bytes(&mrw, tiff);
        const std::pair<ContainerFormat, std::vector<std::byte>> cases[] = {
            { ContainerFormat::Tiff, tiff },
            { ContainerFormat::Tiff, dng_with_nikon_makernote() },
            { ContainerFormat::Jpeg, fixture::make_jpeg_with_exif_xmp().bytes },
            { ContainerFormat::Webp, webp_with_exif() },
            { ContainerFormat::Jp2, jp2_with_exif() },
            { ContainerFormat::Jxl, jxl_with_exif() },
            { ContainerFormat::Avif, avif_with_exif() },
            { ContainerFormat::Heif, heic },
            { ContainerFormat::Mrw, mrw },
            { ContainerFormat::Raf, raf_with_embedded_metadata().bytes },
            { ContainerFormat::X3f, x3f_with_embedded_metadata().bytes },
        };
        QuickInfoOptions opts;
        opts.fields = Fields::Make | Fields::Orientation;
        opts.mode   = QuickInfoMode::CheckHeader;
        for (const auto& [format, bytes] : cases) {
            SCOPED_TRACE(static_cast<unsigned>(format));
            Probe probe { bytes };
            const auto source = make_callback_random_access_source(bytes.size(),
                                                                   &probe,
                                                                   read_probe);
            const auto callback = make_random_access_source_range(source);
            for (const auto& range : { memory_range(bytes), callback }) {
                const auto result = read_image_quick_info(range, opts);
                ASSERT_EQ(result.status, QuickInfoStatus::Ok);
                EXPECT_EQ(result.header_check, QuickHeaderCheck::NotRequested);
                EXPECT_EQ(result.format, format);
                EXPECT_EQ(result.info.present, opts.fields);
                EXPECT_STREQ(result.info.make.data(), "Nikon");
                EXPECT_EQ(result.info.orientation, 6U);
            }
        }
    }

    TEST(ImageQuickInfo, DoesNotClaimIndependentVerificationForTiffOrAvif)
    {
        QuickInfoOptions opts;
        opts.mode        = QuickInfoMode::CheckHeader;
        const auto bytes = tiff_dimensions(640U, 480U);
        const auto tiff  = read_image_quick_info(memory_range(bytes), opts);
        ASSERT_TRUE(tiff.ok());
        EXPECT_EQ(tiff.header_check, QuickHeaderCheck::Unavailable);
        EXPECT_FALSE(tiff.info.header_dimensions.valid());
        EXPECT_EQ(tiff.info.dimensions().width, 640U);
        auto avif       = test_fixture::avif_with_exif();
        const auto item = read_image_quick_info(memory_range(avif), opts);
        ASSERT_TRUE(item.ok());
        EXPECT_EQ(item.header_check, QuickHeaderCheck::Unavailable);
        opts.mode = QuickInfoMode::HeaderOnly;
        EXPECT_EQ(read_image_quick_info(memory_range(avif), opts).status,
                  QuickInfoStatus::Unsupported);
    }

    TEST(ImageQuickInfo, RejectsInvalidOptionsAndOverlappingScratch)
    {
        auto bytes       = jpeg({});
        const auto range = memory_range(bytes);
        QuickInfoOptions opts;
        opts.fields = Fields::None;
        EXPECT_EQ(read_image_quick_info(range, opts).status,
                  QuickInfoStatus::InvalidArgument);
        QuickInfoScratch scratch;
        scratch.compressed = bytes;
        EXPECT_EQ(read_image_quick_info(range, {}, scratch).status,
                  QuickInfoStatus::InvalidArgument);
        scratch = {};
        std::array<std::byte, 128> small;
        scratch.read_window = small;
        EXPECT_EQ(read_image_quick_info(range, {}, scratch).status,
                  QuickInfoStatus::ScratchTooSmall);
        EXPECT_EQ(read_image_quick_info(nullptr).status,
                  QuickInfoStatus::InvalidArgument);
        EXPECT_EQ(read_image_quick_info(".").status, QuickInfoStatus::IoError);
    }

    TEST(ImageQuickInfo, FileReadsUseOffsetsAndSkipLongSegments)
    {
        // Out-of-order reads exercise both the POSIX and Windows file adapters.
        const auto tiff       = tiff_dimensions(640U, 480U);
        auto bytes            = jpeg(tiff);
        const size_t tiff_end = 12U + tiff.size();
        ASSERT_LT(tiff_end, bytes.size());
        const auto tail = bytes.begin() + static_cast<ptrdiff_t>(tiff_end);
        ASSERT_EQ(*tail, std::byte { 0xFFU });
        std::vector<std::byte> app;
        fixture::append_jpeg_segment(&app, 0xffedU,
                                     std::vector<std::byte>(50000U,
                                                            std::byte { 1U }));
        bytes.insert(tail, app.begin(), app.end());
        const std::string path
            = ::testing::TempDir() + "openmeta_quick_"
              + std::to_string(
                  std::chrono::steady_clock::now().time_since_epoch().count())
              + ".bin";
        std::FILE* file = detail::open_binary_file(path.c_str(), "wbx");
        ASSERT_NE(file, nullptr);
        EXPECT_EQ(std::fwrite(bytes.data(), 1U, bytes.size(), file),
                  bytes.size());
        EXPECT_EQ(std::fclose(file), 0);
        const auto fast = read_image_quick_info(path.c_str());
        QuickInfoOptions opts;
        opts.mode          = QuickInfoMode::CheckHeader;
        const auto checked = read_image_quick_info(path.c_str(), opts);
        EXPECT_EQ(std::remove(path.c_str()), 0);
        ASSERT_EQ(fast.status, QuickInfoStatus::Ok);
        EXPECT_EQ(fast.input.requests_issued, 1U);
        EXPECT_EQ(fast.info.focal_length.numerator, 350U);
        ASSERT_EQ(checked.status, QuickInfoStatus::Ok);
        EXPECT_EQ(checked.header_check, QuickHeaderCheck::Match);
        EXPECT_EQ(checked.info.focal_length.numerator, 350U);
        EXPECT_LT(checked.input.bytes_requested, 10000U);
    }

    TEST(ImageQuickInfo, UsesPhotographicExifAndNativeJphDimensions)
    {
        std::vector<std::byte> bytes;
        fixture::append_u32be(&bytes, 12U);
        fixture::append_ascii(&bytes, "jP  ");
        fixture::append_u32be(&bytes, 0x0d0a870aU);
        std::vector<std::byte> brand;
        fixture::append_ascii(&brand, "jph ");
        fixture::append_u32be(&brand, 0U);
        fixture::append_ascii(&brand, "jph ");
        fixture::append_box(&bytes, fourcc('f', 't', 'y', 'p'), brand);
        std::vector<std::byte> image;
        fixture::append_u32be(&image, 480U);
        fixture::append_u32be(&image, 640U);
        fixture::append_u16be(&image, 1U);
        fixture::append_u32be(&image, 0x07070000U);
        std::vector<std::byte> header;
        fixture::append_box(&header, fourcc('i', 'h', 'd', 'r'), image);
        fixture::append_box(&bytes, fourcc('j', 'p', '2', 'h'), header);

        constexpr uint8_t geo[] = { 0xb1, 0x4b, 0xf8, 0xbd, 0x08, 0x3d,
                                    0x4b, 0x43, 0xa5, 0xae, 0x8c, 0xd7,
                                    0xd5, 0xa6, 0xce, 0x03 };
        const auto id           = std::as_bytes(std::span(geo));
        std::vector<std::byte> geotiff(id.begin(), id.end());
        container_test::append_bytes(&geotiff, tiff_dimensions(1U, 1U));
        fixture::append_box(&bytes, fourcc('u', 'u', 'i', 'd'), geotiff);
        std::vector<std::byte> exif;
        fixture::append_ascii(&exif, "JpgTiffExif->JP2");
        container_test::append_bytes(&exif, tiff_dimensions(640U, 480U));
        fixture::append_box(&bytes, fourcc('u', 'u', 'i', 'd'), exif);
        QuickInfoOptions options;
        options.mode      = QuickInfoMode::CheckHeader;
        const auto result = read_image_quick_info(memory_range(bytes), options);
        ASSERT_EQ(result.status, QuickInfoStatus::Ok);
        EXPECT_EQ(result.format, ContainerFormat::Jp2);
        EXPECT_EQ(result.header_check, QuickHeaderCheck::Match);
        EXPECT_EQ(result.info.header_dimensions.width, 640U);
        EXPECT_EQ(result.info.exif_dimensions.height, 480U);
        fixture::append_box(&bytes, fourcc('u', 'u', 'i', 'd'), exif);
        const auto ambiguous = read_image_quick_info(memory_range(bytes),
                                                     options);
        EXPECT_EQ(ambiguous.status, QuickInfoStatus::Ambiguous);
        EXPECT_EQ(ambiguous.info.present, Fields::None);
    }

    TEST(ImageQuickInfo, ReadsPngExifAfterPixelDataWithoutFetchingImageBody)
    {
        auto png = container_test::make_png_fixture();
        png.resize(33U);
        container_test::append_png_chunk(&png, fourcc('I', 'D', 'A', 'T'),
                                         std::vector<std::byte>(256U * 1024U));
        container_test::append_png_chunk(&png, fourcc('e', 'X', 'I', 'f'),
                                         tiff_dimensions(4U, 4U));
        container_test::append_png_chunk(&png, fourcc('I', 'E', 'N', 'D'), {});
        Probe probe { png };
        const auto source = make_callback_random_access_source(png.size(),
                                                               &probe,
                                                               read_probe);
        QuickInfoOptions options;
        options.mode                   = QuickInfoMode::CheckHeader;
        options.limits.max_total_bytes = 8192U;
        const auto result
            = read_image_quick_info(make_random_access_source_range(source),
                                    options);
        ASSERT_EQ(result.status, QuickInfoStatus::Ok);
        EXPECT_EQ(result.header_check, QuickHeaderCheck::Mismatch);
        EXPECT_EQ(result.info.dimensions().width, 2U);
        EXPECT_EQ(result.info.exif_dimensions.width, 4U);
        EXPECT_LE(result.input.bytes_requested, 8192U);
    }

    TEST(ImageQuickInfo, ReadsCanonRootDirectoriesWithoutMakerNotes)
    {
        constexpr uint8_t uuid[] = { 0x85, 0xc0, 0xb6, 0x87, 0x82, 0x0f,
                                     0x11, 0xe0, 0x81, 0x11, 0xf4, 0xce,
                                     0x46, 0x2b, 0x6a, 0x48 };
        const auto signature     = std::as_bytes(std::span(uuid));
        std::vector<std::byte> canon(signature.begin(), signature.end());
        fixture::append_box(&canon, fourcc('C', 'M', 'T', '1'),
                            fixture::make_short_tiff(0x0112U, 8U));
        fixture::append_box(&canon, fourcc('C', 'M', 'T', '2'),
                            fixture::make_short_tiff(0xa405U, 75U));
        fixture::append_box(&canon, fourcc('C', 'M', 'T', '3'),
                            fixture::make_short_tiff(0x0112U, 3U));
        std::vector<std::byte> brand;
        fixture::append_ascii(&brand, "crx ");
        fixture::append_u32be(&brand, 0U);
        std::vector<std::byte> bytes;
        fixture::append_box(&bytes, fourcc('f', 't', 'y', 'p'), brand);
        fixture::append_box(&bytes, fourcc('u', 'u', 'i', 'd'), canon);
        const auto result = read_image_quick_info(memory_range(bytes));
        ASSERT_TRUE(result.ok());
        EXPECT_EQ(result.format, ContainerFormat::Cr3);
        EXPECT_EQ(result.info.orientation, 8U);
        EXPECT_EQ(result.info.focal_length_35mm, 75U);
        EXPECT_EQ(result.info.present,
                  Fields::Orientation | Fields::FocalLength35mm);
    }

    TEST(ImageQuickInfo, ReassemblesOnlyTheSelectedAvifExifItem)
    {
        auto bytes = test_fixture::avif_with_exif();
        // Split the existing fixture's idat item into two absolute extents.
        const auto tiff     = test_fixture::tiff_with_nikon_makernote();
        const size_t length = 4U + tiff.size();
        const size_t iloc   = bytes.size() - length - 8U - 32U;
        ASSERT_EQ(std::memcmp(bytes.data() + iloc + 4U, "iloc", 4U), 0);
        fixture::write_u32be(&bytes, 20U,
                             static_cast<uint32_t>(bytes.size() - 20U + 8U));
        fixture::write_u32be(&bytes, iloc, 40U);
        bytes[iloc + 23U] = std::byte { 2U };
        fixture::write_u32be(&bytes, iloc + 28U, 20U);
        bytes.insert(bytes.begin() + static_cast<ptrdiff_t>(iloc + 32U), 8U,
                     std::byte {});
        fixture::write_u32be(&bytes, iloc + 32U, 20U);
        fixture::write_u32be(&bytes, iloc + 36U,
                             static_cast<uint32_t>(length - 20U));
        EXPECT_EQ(read_image_quick_info(memory_range(bytes)).status,
                  QuickInfoStatus::ScratchTooSmall);
        std::array<std::byte, 512> payload;
        QuickInfoScratch scratch;
        scratch.payload = payload;
        Probe probe { bytes };
        const auto range = make_random_access_source_range(
            make_callback_random_access_source(bytes.size(), &probe,
                                               read_probe));
        const auto result = read_image_quick_info(range, {}, scratch);
        ASSERT_EQ(result.status, QuickInfoStatus::Ok);
        EXPECT_EQ(result.info.orientation, 6U);
        EXPECT_STREQ(result.info.make.data(), "Nikon");
        QuickInfoOptions limited;
        limited.limits.max_total_bytes = bytes.size();
        const auto failure = read_image_quick_info(range, limited, scratch);
        EXPECT_EQ(failure.status, QuickInfoStatus::LimitExceeded);
        EXPECT_EQ(failure.input.code, RandomAccessReadCode::ByteLimitExceeded);
        EXPECT_EQ(failure.info.present, Fields::None);
    }

#if defined(OPENMETA_HAS_BROTLI_ENCODER) && OPENMETA_HAS_BROTLI_ENCODER \
    && OPENMETA_HAS_BROTLI
    TEST(ImageQuickInfo, ReadsCompressedJxlExifWithCallerStorage)
    {
        const auto plain = fixture::exif_box_payload(
            tiff_dimensions(400U, 300U));
        std::vector<std::byte> brob;
        fixture::append_ascii(&brob, "Exif");
        size_t size = BrotliEncoderMaxCompressedSize(plain.size());
        brob.resize(4U + size);
        ASSERT_TRUE(BrotliEncoderCompress(
            4, 22, BROTLI_MODE_GENERIC, plain.size(),
            reinterpret_cast<const uint8_t*>(plain.data()), &size,
            reinterpret_cast<uint8_t*>(brob.data() + 4U)));
        brob.resize(4U + size);
        auto jxl = test_fixture::jxl_with_exif();
        jxl.resize(12U);
        fixture::append_box(&jxl, fourcc('b', 'r', 'o', 'b'), brob);
        std::array<std::byte, 256> compressed;
        std::array<std::byte, 256> payload;
        QuickInfoScratch scratch;
        scratch.payload = payload;
        EXPECT_EQ(read_image_quick_info(memory_range(jxl), {}, scratch).status,
                  QuickInfoStatus::ScratchTooSmall);
        scratch.compressed = compressed;
        const auto result  = read_image_quick_info(memory_range(jxl), {},
                                                   scratch);
        ASSERT_EQ(result.status, QuickInfoStatus::Ok);
        EXPECT_EQ(result.info.dimensions().width, 400U);
        EXPECT_EQ(result.info.focal_length.denominator, 10U);
    }
#endif

}  // namespace
}  // namespace openmeta
