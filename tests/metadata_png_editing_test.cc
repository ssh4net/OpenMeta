// SPDX-License-Identifier: Apache-2.0

#include "../src/openmeta/metadata_png_creation_internal.h"
#include "metadata_container_test_fixture.h"

#include "openmeta/metadata_transfer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    using Bytes = std::vector<std::byte>;

    static Bytes itxt_payload(std::string_view keyword,
                              std::string_view language,
                              std::string_view translated,
                              std::string_view text)
    {
        Bytes payload;
        for (const char value : keyword)
            payload.push_back(static_cast<std::byte>(value));
        payload.push_back(std::byte { 0U });
        payload.push_back(std::byte { 0U });
        payload.push_back(std::byte { 0U });
        for (const char value : language)
            payload.push_back(static_cast<std::byte>(value));
        payload.push_back(std::byte { 0U });
        for (const char value : translated)
            payload.push_back(static_cast<std::byte>(value));
        payload.push_back(std::byte { 0U });
        for (const char value : text)
            payload.push_back(static_cast<std::byte>(value));
        return payload;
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
            if (offset + static_cast<size_t>(length) + 12U > png->size())
                return;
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

    static std::vector<std::string> png_text_values(const MetaStore& store,
                                                    std::string_view keyword,
                                                    std::string_view field)
    {
        std::vector<std::string> values;
        for (const EntryId id :
             store.find_all(make_png_text_key_view(keyword, field))) {
            const Entry& entry = store.entries()[id];
            const auto bytes   = store.arena().span(entry.value.data.span);
            values.emplace_back(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
        }
        return values;
    }

    static Bytes png_chunk(uint32_t type, std::span<const std::byte> payload)
    {
        Bytes chunk;
        container_test::append_png_chunk(&chunk, type, payload);
        return chunk;
    }

    static bool contains_bytes(std::span<const std::byte> bytes,
                               std::span<const std::byte> needle)
    {
        return std::search(bytes.begin(), bytes.end(), needle.begin(),
                           needle.end())
               != bytes.end();
    }

    TEST(MetadataPngEditing,
         AppendKeepsLocalizedCollectionOrderAfterPostIdatChunks)
    {
        Bytes input       = container_test::make_png_fixture();
        const Bytes first = itxt_payload("Collection", "EN", "", "old-one");
        const std::array<std::byte, 4U> unrelated = {
            std::byte { 's' },
            std::byte { 'a' },
            std::byte { 'f' },
            std::byte { 'e' },
        };
        const Bytes middle = itxt_payload("Related", "", "", "leave-in-place");
        const Bytes second = itxt_payload("Collection", "en", "", "old-two");
        append_before_iend(&input, fourcc('i', 'T', 'X', 't'), first);
        append_before_iend(&input, fourcc('v', 'p', 'A', 'g'), unrelated);
        append_before_iend(&input, fourcc('i', 'T', 'X', 't'), middle);
        append_before_iend(&input, fourcc('i', 'T', 'X', 't'), second);

        const detail::NamedPngTextEdit requested[] = {
            { "Collection", "eN", "new-one", 7U },
            { "Collection", "EN", "new-two", 9U },
        };
        Bytes output;
        const MetadataNamedEditResult result
            = detail::edit_png_text(input, MetadataNamedEditMode::Append,
                                    requested, &output);
        ASSERT_EQ(result.status, MetadataNamedEditStatus::Ok);
        EXPECT_EQ(result.added, 2U);
        EXPECT_EQ(result.removed, 0U);
        EXPECT_EQ(result.failed_field, kInvalidMetadataCreationFieldIndex);

        const ReadTransferSourceSnapshotBytesResult read
            = read_transfer_source_snapshot_bytes(output);
        ASSERT_EQ(read.status, TransferStatus::Ok);
        EXPECT_EQ(png_text_values(read.snapshot.store, "Collection", "text"),
                  (std::vector<std::string> { "old-one", "old-two", "new-one",
                                              "new-two" }));
        const Bytes unrelated_chunk = png_chunk(fourcc('v', 'p', 'A', 'g'),
                                                unrelated);
        EXPECT_TRUE(contains_bytes(output, unrelated_chunk));
        const Bytes middle_chunk = png_chunk(fourcc('i', 'T', 'X', 't'),
                                             middle);
        EXPECT_TRUE(contains_bytes(output, middle_chunk));

        Bytes alias = input;
        const MetadataNamedEditResult alias_result
            = detail::edit_png_text(std::span<const std::byte>(alias),
                                    MetadataNamedEditMode::Append, requested,
                                    &alias);
        ASSERT_EQ(alias_result.status, MetadataNamedEditStatus::Ok);
        EXPECT_EQ(alias, output);
    }

    TEST(MetadataPngEditing, ReplaceReplacesEveryLocalizedWireOccurrence)
    {
        Bytes input         = container_test::make_png_fixture();
        const Bytes old_one = itxt_payload("Collection", "EN", "", "old-one");
        const Bytes between = itxt_payload("Related", "", "", "keep-between");
        const Bytes old_two = itxt_payload("Collection", "en", "", "old-two");
        append_before_iend(&input, fourcc('i', 'T', 'X', 't'), old_one);
        append_before_iend(&input, fourcc('i', 'T', 'X', 't'), between);
        append_before_iend(&input, fourcc('i', 'T', 'X', 't'), old_two);

        const detail::NamedPngTextEdit requested[] = {
            { "Collection", "en", "replacement-one", 3U },
            { "Collection", "EN", "replacement-two", 4U },
        };
        Bytes output;
        const auto result
            = detail::edit_png_text(input, MetadataNamedEditMode::Replace,
                                    requested, &output);
        ASSERT_EQ(result.status, MetadataNamedEditStatus::Ok);
        EXPECT_EQ(result.removed, 2U);
        EXPECT_EQ(result.added, 2U);

        const auto read = read_transfer_source_snapshot_bytes(output);
        ASSERT_EQ(read.status, TransferStatus::Ok);
        EXPECT_EQ(png_text_values(read.snapshot.store, "Collection", "text"),
                  (std::vector<std::string> { "replacement-one",
                                              "replacement-two" }));
        EXPECT_TRUE(contains_bytes(output, png_chunk(fourcc('i', 'T', 'X', 't'),
                                                     between)));
        EXPECT_FALSE(
            contains_bytes(output,
                           png_chunk(fourcc('i', 'T', 'X', 't'), old_one)));
        EXPECT_FALSE(
            contains_bytes(output,
                           png_chunk(fourcc('i', 'T', 'X', 't'), old_two)));
    }

    TEST(MetadataPngEditing, RemoveSelectsOnlyOneLocalizedGroup)
    {
        Bytes input         = container_test::make_png_fixture();
        const Bytes english = itxt_payload("Title", "EN", "", "english");
        const Bytes french  = itxt_payload("Title", "fr", "", "francais");
        append_before_iend(&input, fourcc('i', 'T', 'X', 't'), english);
        append_before_iend(&input, fourcc('i', 'T', 'X', 't'), french);
        const detail::NamedPngTextEdit request { "Title", "en", "", 11U };

        Bytes output;
        const auto result
            = detail::edit_png_text(input, MetadataNamedEditMode::Remove,
                                    std::span(&request, 1U), &output);
        ASSERT_EQ(result.status, MetadataNamedEditStatus::Ok);
        EXPECT_EQ(result.removed, 1U);
        EXPECT_EQ(result.added, 0U);
        const auto read = read_transfer_source_snapshot_bytes(output);
        ASSERT_EQ(read.status, TransferStatus::Ok);
        EXPECT_TRUE(png_text_values(read.snapshot.store, "Title", "language")
                    == std::vector<std::string> { "fr" });
        EXPECT_TRUE(png_text_values(read.snapshot.store, "Title", "text")
                    == std::vector<std::string> { "francais" });
        EXPECT_FALSE(
            contains_bytes(output,
                           png_chunk(fourcc('i', 'T', 'X', 't'), english)));
        EXPECT_TRUE(contains_bytes(output, png_chunk(fourcc('i', 'T', 'X', 't'),
                                                     french)));
    }

    TEST(MetadataPngEditing, AddAndPreconditionFailuresAreTransactional)
    {
        const Bytes input = container_test::make_png_fixture();
        const detail::NamedPngTextEdit add { "Title", "", "new", 2U };
        Bytes output { std::byte { 0xA5U }, std::byte { 0x5AU } };
        const auto added = detail::edit_png_text(input,
                                                 MetadataNamedEditMode::Add,
                                                 std::span(&add, 1U), &output);
        ASSERT_EQ(added.status, MetadataNamedEditStatus::Ok);
        EXPECT_EQ(added.added, 1U);
        EXPECT_EQ(added.removed, 0U);
        const Bytes sentinel { std::byte { 0xA5U }, std::byte { 0x5AU } };

        const detail::NamedPngTextEdit occupied { "Comment", "", "new", 17U };
        output = sentinel;
        const auto conflict
            = detail::edit_png_text(input, MetadataNamedEditMode::Add,
                                    std::span(&occupied, 1U), &output);
        EXPECT_EQ(conflict.status, MetadataNamedEditStatus::AlreadyExists);
        EXPECT_EQ(conflict.failed_field, 17U);
        EXPECT_EQ(conflict.added, 0U);
        EXPECT_EQ(conflict.removed, 0U);
        EXPECT_EQ(output, sentinel);

        Bytes repeated             = input;
        const Bytes collection_one = itxt_payload("Collection", "EN", "",
                                                  "one");
        const Bytes collection_two = itxt_payload("Collection", "en", "",
                                                  "two");
        append_before_iend(&repeated, fourcc('i', 'T', 'X', 't'),
                           collection_one);
        append_before_iend(&repeated, fourcc('i', 'T', 'X', 't'),
                           collection_two);
        const detail::NamedPngTextEdit repeated_add[] = {
            { "Collection", "en", "new-one", 41U },
            { "Collection", "EN", "new-two", 43U },
        };
        output = sentinel;
        const auto repeated_conflict
            = detail::edit_png_text(repeated, MetadataNamedEditMode::Add,
                                    repeated_add, &output);
        EXPECT_EQ(repeated_conflict.status,
                  MetadataNamedEditStatus::AlreadyExists);
        EXPECT_EQ(repeated_conflict.failed_field, 41U);
        EXPECT_EQ(repeated_conflict.added, 0U);
        EXPECT_EQ(repeated_conflict.removed, 0U);
        EXPECT_EQ(output, sentinel);

        const detail::NamedPngTextEdit missing { "Missing", "", "new", 29U };
        const auto replace_missing
            = detail::edit_png_text(input, MetadataNamedEditMode::Replace,
                                    std::span(&missing, 1U), &output);
        EXPECT_EQ(replace_missing.status, MetadataNamedEditStatus::Missing);
        EXPECT_EQ(replace_missing.failed_field, 29U);
        EXPECT_EQ(replace_missing.added, 0U);
        EXPECT_EQ(replace_missing.removed, 0U);
        EXPECT_EQ(output, sentinel);

        const detail::NamedPngTextEdit missing_remove { "Missing", "", "",
                                                        31U };
        const auto remove_missing
            = detail::edit_png_text(input, MetadataNamedEditMode::Remove,
                                    std::span(&missing_remove, 1U), &output);
        EXPECT_EQ(remove_missing.status, MetadataNamedEditStatus::Missing);
        EXPECT_EQ(remove_missing.failed_field, 31U);
        EXPECT_EQ(remove_missing.added, 0U);
        EXPECT_EQ(remove_missing.removed, 0U);
        EXPECT_EQ(output, sentinel);
    }

    TEST(MetadataPngEditing, RejectsUndecodableTextAndUnsafeCarrier)
    {
        const detail::NamedPngTextEdit request { "Title", "", "value", 0U };
        Bytes output { std::byte { 0xA5U } };
        const Bytes sentinel = output;

        Bytes undecodable = container_test::make_png_fixture();
        const std::array<std::byte, 8U> bad_ztxt = {
            std::byte { 'T' }, std::byte { 'i' },   std::byte { 't' },
            std::byte { 'l' }, std::byte { 'e' },   std::byte { 0U },
            std::byte { 0U },  std::byte { 0xFFU },
        };
        append_before_iend(&undecodable, fourcc('z', 'T', 'X', 't'), bad_ztxt);
        const auto malformed
            = detail::edit_png_text(undecodable, MetadataNamedEditMode::Add,
                                    std::span(&request, 1U), &output);
        EXPECT_EQ(malformed.status, MetadataNamedEditStatus::InputReadFailed);
        EXPECT_EQ(output, sentinel);

        Bytes unsafe = container_test::make_png_fixture();
        const std::array<std::byte, 1U> cabx_payload { std::byte { 0U } };
        append_before_iend(&unsafe, fourcc('c', 'a', 'B', 'X'), cabx_payload);
        const auto cabx
            = detail::edit_png_text(unsafe, MetadataNamedEditMode::Add,
                                    std::span(&request, 1U), &output);
        EXPECT_EQ(cabx.status, MetadataNamedEditStatus::UnsafeCarrier);
        EXPECT_EQ(output, sentinel);
    }

    TEST(MetadataPngEditing, ValidCompressedInputKeepsNoZlibBehavior)
    {
        Bytes input                    = container_test::make_png_fixture();
        constexpr uint8_t compressed[] = {
            'T',   'i',   't',   'l',   'e',   0U,    0U,
            0x78U, 0x9CU, 0x4BU, 0x4EU, 0x4CU, 0x7BU, 0x09U,
            0x00U, 0x04U, 0x68U, 0x02U, 0x14U,
        };
        append_before_iend(&input, fourcc('z', 'T', 'X', 't'),
                           std::as_bytes(std::span(compressed)));
        const detail::NamedPngTextEdit request { "Annotation", "", "new", 5U };
        Bytes output { std::byte { 0xA5U } };
        const Bytes sentinel = output;
        const auto result
            = detail::edit_png_text(input, MetadataNamedEditMode::Add,
                                    std::span(&request, 1U), &output);
#if defined(OPENMETA_HAS_ZLIB) && OPENMETA_HAS_ZLIB
        ASSERT_EQ(result.status, MetadataNamedEditStatus::Ok);
        EXPECT_EQ(result.added, 1U);
        EXPECT_EQ(result.removed, 0U);
        ASSERT_NE(output, input);
#else
        EXPECT_EQ(result.status, MetadataNamedEditStatus::InputReadFailed);
        EXPECT_EQ(result.added, 0U);
        EXPECT_EQ(result.removed, 0U);
        EXPECT_EQ(output, sentinel);
#endif
    }

}  // namespace
}  // namespace openmeta
