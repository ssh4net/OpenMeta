// SPDX-License-Identifier: Apache-2.0

#include "metadata_container_test_fixture.h"
#include "openmeta/metadata_create_only.h"

#include "openmeta/metadata_transfer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    using Bytes = std::vector<std::byte>;

    constexpr MetadataAssignment kMixedText[] = { { "PNG:Collection", "first" },
                                                  { "PNG:Title", "middle" },
                                                  { "PNG:Collection", "last" } };

    static MetadataNamedOptions synchronized_text()
    {
        MetadataNamedOptions options;
        options.synchronize = true;
        return options;
    }

    static void append_before_iend(Bytes* png, uint32_t type,
                                   std::span<const std::byte> payload)
    {
        size_t offset = 8U;
        while (offset + 12U <= png->size()) {
            const uint32_t length
                = (static_cast<uint32_t>(
                       std::to_integer<uint8_t>((*png)[offset]))
                   << 24U)
                  | (static_cast<uint32_t>(
                         std::to_integer<uint8_t>((*png)[offset + 1U]))
                     << 16U)
                  | (static_cast<uint32_t>(
                         std::to_integer<uint8_t>((*png)[offset + 2U]))
                     << 8U)
                  | static_cast<uint32_t>(
                      std::to_integer<uint8_t>((*png)[offset + 3U]));
            if (offset + static_cast<size_t>(length) + 12U > png->size()) {
                return;
            }
            if ((*png)[offset + 4U] == std::byte { 'I' }
                && (*png)[offset + 5U] == std::byte { 'E' }
                && (*png)[offset + 6U] == std::byte { 'N' }
                && (*png)[offset + 7U] == std::byte { 'D' }) {
                Bytes chunk;
                container_test::append_png_chunk(&chunk, type, payload);
                png->insert(png->begin() + static_cast<std::ptrdiff_t>(offset),
                            chunk.begin(), chunk.end());
                return;
            }
            offset += static_cast<size_t>(length) + 12U;
        }
    }

    static Bytes itxt_payload(std::string_view keyword,
                              std::string_view language,
                              std::string_view translated,
                              std::string_view text)
    {
        Bytes payload;
        for (const char value : keyword) {
            payload.push_back(static_cast<std::byte>(value));
        }
        payload.push_back(std::byte { 0U });
        payload.push_back(std::byte { 0U });
        payload.push_back(std::byte { 0U });
        for (const char value : language) {
            payload.push_back(static_cast<std::byte>(value));
        }
        payload.push_back(std::byte { 0U });
        for (const char value : translated) {
            payload.push_back(static_cast<std::byte>(value));
        }
        payload.push_back(std::byte { 0U });
        for (const char value : text) {
            payload.push_back(static_cast<std::byte>(value));
        }
        return payload;
    }

    static std::vector<std::string>
    png_text_keywords(std::span<const std::byte> png)
    {
        std::vector<std::string> keywords;
        size_t offset = 8U;
        while (offset + 12U <= png.size()) {
            const uint32_t length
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
            if (static_cast<uint64_t>(offset) + length + 12U > png.size()) {
                break;
            }
            const std::string_view type(reinterpret_cast<const char*>(
                                            png.data() + offset + 4U),
                                        4U);
            if (type == "tEXt" || type == "zTXt" || type == "iTXt") {
                const size_t start = offset + 8U;
                size_t end         = start;
                while (end < start + length
                       && std::to_integer<uint8_t>(png[end]) != 0U) {
                    ++end;
                }
                if (end < start + length) {
                    keywords.emplace_back(reinterpret_cast<const char*>(
                                              png.data() + start),
                                          end - start);
                }
            }
            if (type == "IEND") {
                break;
            }
            offset += static_cast<size_t>(length) + 12U;
        }
        return keywords;
    }

    static void replace_u32_be(Bytes* bytes, size_t offset, uint32_t value)
    {
        (*bytes)[offset]      = static_cast<std::byte>((value >> 24U) & 0xFFU);
        (*bytes)[offset + 1U] = static_cast<std::byte>((value >> 16U) & 0xFFU);
        (*bytes)[offset + 2U] = static_cast<std::byte>((value >> 8U) & 0xFFU);
        (*bytes)[offset + 3U] = static_cast<std::byte>(value & 0xFFU);
    }

    static void recalc_ihdr_crc(Bytes* png)
    {
        const uint32_t type = fourcc('I', 'H', 'D', 'R');
        const std::span<const std::byte> data(png->data() + 16U, 13U);
        replace_u32_be(png, 29U, container_test::png_crc32(type, data));
    }

    TEST(MetadataPngCreation, AddsUtf8ItxtBeforeIdatAndKeepsExistingText)
    {
        Bytes input = container_test::make_png_fixture();
        const std::array<std::byte, 4U> unknown_payload = {
            std::byte { 'k' },
            std::byte { 'e' },
            std::byte { 'e' },
            std::byte { 'p' },
        };
        append_before_iend(&input, fourcc('v', 'p', 'A', 'g'), unknown_payload);
        const MetadataAssignment requested[]
            = { { "PNG:Title-en-US", "Café, night sky" } };
        Bytes output;
        const MetadataCreateOnlyResult result
            = create_missing_metadata(input, requested, &output);
        ASSERT_TRUE(result.ok())
            << metadata_create_only_status_name(result.status);
        EXPECT_EQ(result.created, 2U);
        EXPECT_EQ(result.preserved, 0U);
        ASSERT_GT(output.size(), input.size());

        const std::array<std::byte, 4U> idat_type = {
            std::byte { 'I' },
            std::byte { 'D' },
            std::byte { 'A' },
            std::byte { 'T' },
        };
        const std::array<std::byte, 4U> itxt_type = {
            std::byte { 'i' },
            std::byte { 'T' },
            std::byte { 'X' },
            std::byte { 't' },
        };
        const auto idat = std::search(output.begin(), output.end(),
                                      idat_type.begin(), idat_type.end());
        ASSERT_NE(idat, output.end());
        const auto itxt = std::search(output.begin(), idat, itxt_type.begin(),
                                      itxt_type.end());
        EXPECT_NE(itxt, idat);
        EXPECT_NE(std::search(output.begin(), output.end(),
                              container_test::kPngText.begin(),
                              container_test::kPngText.end()),
                  output.end());
        EXPECT_NE(std::search(output.begin(), output.end(),
                              unknown_payload.begin(), unknown_payload.end()),
                  output.end());
        const ReadTransferSourceSnapshotBytesResult read
            = read_transfer_source_snapshot_bytes(output);
        ASSERT_EQ(read.status, TransferStatus::Ok);
        EXPECT_EQ(read.snapshot.store
                      .find_all(make_png_text_key_view("Title", "language"))
                      .size(),
                  1U);
        EXPECT_EQ(read.snapshot.store
                      .find_all(make_png_text_key_view("Title", "text"))
                      .size(),
                  1U);
        Bytes alias = input;
        const MetadataCreateOnlyResult alias_result
            = create_missing_metadata(std::span<const std::byte>(alias),
                                      requested, &alias);
        ASSERT_TRUE(alias_result.ok());
        EXPECT_EQ(alias, output);
    }

    TEST(MetadataPngCreation,
         ExistingChunkProtectsAndSynchronizeIsTransactional)
    {
        const Bytes input = container_test::make_png_fixture();
        const MetadataAssignment requested[]
            = { { "PNG:Comment", "replace me" } };
        Bytes output { std::byte { 0xAAU } };
        const MetadataCreateOnlyResult result
            = create_missing_metadata(input, requested, &output);
        ASSERT_TRUE(result.ok())
            << metadata_create_only_status_name(result.status);
        EXPECT_EQ(result.created, 0U);
        EXPECT_EQ(result.preserved, 1U);
        EXPECT_EQ(output, input);
        Bytes alias = input;
        const MetadataCreateOnlyResult alias_result
            = create_missing_metadata(std::span<const std::byte>(alias),
                                      requested, &alias);
        ASSERT_TRUE(alias_result.ok());
        EXPECT_EQ(alias, input);

        Bytes sentinel { std::byte { 0xA5U }, std::byte { 0x5AU } };
        const Bytes before = sentinel;
        const MetadataCreateOnlyResult conflict
            = create_missing_metadata(input, requested, &sentinel,
                                      synchronized_text());
        EXPECT_EQ(conflict.status,
                  MetadataCreateOnlyStatus::IncompatibleMetadata);
        EXPECT_EQ(sentinel, before);
    }

    TEST(MetadataPngCreation, DetachedEncoderEmitsOnlyChunkFrames)
    {
        constexpr auto requested = std::span(kMixedText);
        Bytes frames;
        ASSERT_TRUE(create_metadata_text_frames(ContainerFormat::Png, requested,
                                                &frames)
                        .ok());
        ASSERT_GT(frames.size(), 12U);
        const Bytes png = container_test::make_png_fixture();
        Bytes framed;
        framed.insert(framed.end(), png.begin(), png.begin() + 8);
        framed.insert(framed.end(), frames.begin(), frames.end());
        const std::vector<std::string> keywords = png_text_keywords(framed);
        ASSERT_EQ(keywords.size(), 3U);
        EXPECT_EQ(keywords[0U], "Collection");
        EXPECT_EQ(keywords[1U], "Title");
        EXPECT_EQ(keywords[2U], "Collection");
    }

    TEST(MetadataPngCreation, EditKeepsInterleavedCollectionOrder)
    {
        const Bytes input        = container_test::make_png_fixture();
        constexpr auto requested = std::span(kMixedText);
        Bytes output;
        const MetadataCreateOnlyResult result
            = create_missing_metadata(input, requested, &output);
        ASSERT_TRUE(result.ok())
            << metadata_create_only_status_name(result.status);
        EXPECT_EQ(result.created, 3U);
        const std::vector<std::string> keywords = png_text_keywords(output);
        ASSERT_EQ(keywords.size(), 4U);
        EXPECT_EQ(keywords[0U], "Collection");
        EXPECT_EQ(keywords[1U], "Title");
        EXPECT_EQ(keywords[2U], "Collection");
        EXPECT_EQ(keywords[3U], "Comment");
    }

    TEST(MetadataPngCreation, SynchronizeReadsLatin1FromCompressedZtxt)
    {
        Bytes input = container_test::make_png_fixture();
        // zlib-compressed Latin-1 "café". The same fixture runs without zlib.
        constexpr uint8_t stream[] = { 'T',  'i',  't',  'l',  'e',  0,    0,
                                       0x78, 0x9c, 0x4b, 0x4e, 0x4c, 0x7b, 0x09,
                                       0x00, 0x04, 0x68, 0x02, 0x14 };
        const auto payload         = std::as_bytes(std::span(stream));
        append_before_iend(&input, fourcc('z', 'T', 'X', 't'), payload);
        const MetadataAssignment requested[] = { { "PNG:Title", "café" } };
        Bytes output;
        const MetadataCreateOnlyResult result
            = create_missing_metadata(input, requested, &output,
                                      synchronized_text());
#if defined(OPENMETA_HAS_ZLIB) && OPENMETA_HAS_ZLIB
        ASSERT_TRUE(result.ok())
            << metadata_create_only_status_name(result.status);
        EXPECT_EQ(result.created, 0U);
        EXPECT_EQ(result.preserved, 1U);
        EXPECT_EQ(output, input);
#else
        EXPECT_EQ(result.status, MetadataCreateOnlyStatus::InputReadFailed);
        EXPECT_TRUE(output.empty());
#endif
    }

    TEST(MetadataPngCreation, LocalizedCompressedTextProtectsOnlyItsLanguage)
    {
        Bytes input = container_test::make_png_fixture();
        // Compressed UTF-8 "café" with a translated keyword.
        Bytes payload              = itxt_payload("Title", "fr", "Titre", "");
        payload[6]                 = std::byte { 1U };
        constexpr uint8_t stream[] = { 0x78, 0x9c, 0x4b, 0x4e, 0x4c, 0x3b, 0xbc,
                                       0x12, 0x00, 0x06, 0xd9, 0x02, 0x97 };
        const auto compressed      = std::as_bytes(std::span(stream));
        payload.insert(payload.end(), compressed.begin(), compressed.end());
        append_before_iend(&input, fourcc('i', 'T', 'X', 't'), payload);
        const MetadataAssignment requested[] = { { "PNG:Title-FR", "café" },
                                                 { "PNG:Title", "coffee" } };
        Bytes output;
        const auto result = create_missing_metadata(input, requested, &output,
                                                    synchronized_text());
#if defined(OPENMETA_HAS_ZLIB) && OPENMETA_HAS_ZLIB
        ASSERT_TRUE(result.ok())
            << metadata_create_only_status_name(result.status);
        EXPECT_EQ(result.created, 1U);
        EXPECT_EQ(result.preserved, 3U);
        EXPECT_NE(std::search(output.begin(), output.end(), payload.begin(),
                              payload.end()),
                  output.end());
        const Bytes first = output;
        const auto repeat = create_missing_metadata(output, requested, &output,
                                                    synchronized_text());
        ASSERT_TRUE(repeat.ok());
        EXPECT_EQ(repeat.created, 0U);
        EXPECT_EQ(repeat.preserved, 4U);
        EXPECT_EQ(output, first);
#else
        EXPECT_EQ(result.status, MetadataCreateOnlyStatus::InputReadFailed);
        EXPECT_TRUE(output.empty());
#endif
    }

    TEST(MetadataPngCreation, PreservesTranslatedKeywordAndCountsTheWholeChunk)
    {
        Bytes input         = container_test::make_png_fixture();
        const Bytes payload = itxt_payload("Title", "EN", "Titre", "old value");
        append_before_iend(&input, fourcc('i', 'T', 'X', 't'), payload);
        const MetadataAssignment requested[]
            = { { "PNG:Title-en", "old value" } };
        Bytes output;
        const MetadataCreateOnlyResult result
            = create_missing_metadata(input, requested, &output,
                                      synchronized_text());
        ASSERT_TRUE(result.ok())
            << metadata_create_only_status_name(result.status);
        EXPECT_EQ(result.created, 0U);
        EXPECT_EQ(result.preserved, 3U);
        EXPECT_EQ(output, input);
    }

    TEST(MetadataPngCreation, RejectsCabxBadCrcInvalidHeaderAndTrailer)
    {
        const MetadataAssignment requested[] = { { "PNG:Title", "new" } };
        Bytes cabx = container_test::make_png_fixture();
        const std::array<std::byte, 1U> unsafe_data = { std::byte { 0U } };
        append_before_iend(&cabx, fourcc('c', 'a', 'B', 'X'), unsafe_data);
        Bytes output { std::byte { 0xA5U } };
        MetadataCreateOnlyResult result
            = create_missing_metadata(cabx, requested, &output);
        EXPECT_EQ(result.status, MetadataCreateOnlyStatus::UnsafeCarrier);
        EXPECT_EQ(output, Bytes({ std::byte { 0xA5U } }));

        Bytes bad_crc = container_test::make_png_fixture();
        bad_crc[bad_crc.size() - 13U] ^= std::byte { 0x01U };
        result = create_missing_metadata(bad_crc, requested, &output);
        EXPECT_EQ(result.status, MetadataCreateOnlyStatus::InputReadFailed);

        Bytes bad_header = container_test::make_png_fixture();
        replace_u32_be(&bad_header, 16U, 0x80000000U);
        recalc_ihdr_crc(&bad_header);
        result = create_missing_metadata(bad_header, requested, &output);
        EXPECT_EQ(result.status, MetadataCreateOnlyStatus::InputReadFailed);

        Bytes trailer = container_test::make_png_fixture();
        trailer.push_back(std::byte { 0x01U });
        result = create_missing_metadata(trailer, requested, &output);
        EXPECT_EQ(result.status, MetadataCreateOnlyStatus::InputReadFailed);
    }

    TEST(MetadataPngCreation, RejectsMalformedTextAndMissingPalette)
    {
        const MetadataAssignment requested[] = { { "PNG:Title", "new" } };
        Bytes malformed = container_test::make_png_fixture();
        const std::array<std::byte, 5U> bad_itxt = {
            std::byte { 'T' }, std::byte { 0U },  std::byte { 0U },
            std::byte { 0U },  std::byte { 'e' },
        };
        append_before_iend(&malformed, fourcc('i', 'T', 'X', 't'), bad_itxt);
        Bytes output;
        MetadataCreateOnlyResult result
            = create_missing_metadata(malformed, requested, &output);
        EXPECT_EQ(result.status, MetadataCreateOnlyStatus::InputReadFailed);

        Bytes undecodable = container_test::make_png_fixture();
        const std::array<std::byte, 8U> bad_ztxt = {
            std::byte { 'T' }, std::byte { 'i' },   std::byte { 't' },
            std::byte { 'l' }, std::byte { 'e' },   std::byte { 0U },
            std::byte { 0U },  std::byte { 0xFFU },
        };
        append_before_iend(&undecodable, fourcc('z', 'T', 'X', 't'), bad_ztxt);
        output = { std::byte { 0xA5U } };
        result = create_missing_metadata(undecodable, requested, &output);
        EXPECT_EQ(result.status, MetadataCreateOnlyStatus::InputReadFailed);
        EXPECT_EQ(output, Bytes({ std::byte { 0xA5U } }));

        Bytes indexed = container_test::make_png_fixture();
        indexed[25U]  = std::byte { 3U };
        recalc_ihdr_crc(&indexed);
        result = create_missing_metadata(indexed, requested, &output);
        EXPECT_EQ(result.status, MetadataCreateOnlyStatus::InputReadFailed);

        Bytes unknown_critical = container_test::make_png_fixture();
        const std::array<std::byte, 1U> critical_data = { std::byte { 0U } };
        append_before_iend(&unknown_critical, fourcc('A', 'B', 'C', 'D'),
                           critical_data);
        result = create_missing_metadata(unknown_critical, requested, &output);
        EXPECT_EQ(result.status, MetadataCreateOnlyStatus::InputReadFailed);

        Bytes misplaced_palette = container_test::make_png_fixture();
        const std::array<std::byte, 3U> palette = {
            std::byte { 0U },
            std::byte { 0U },
            std::byte { 0U },
        };
        append_before_iend(&misplaced_palette, fourcc('P', 'L', 'T', 'E'),
                           palette);
        result = create_missing_metadata(misplaced_palette, requested, &output);
        EXPECT_EQ(result.status, MetadataCreateOnlyStatus::InputReadFailed);
    }

}  // namespace
}  // namespace openmeta
