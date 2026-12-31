// SPDX-License-Identifier: Apache-2.0

#include "metadata_png_creation_internal.h"

#include "gps_edit_internal.h"
#include "metadata_logical_field_internal.h"
#include "openmeta/metadata_transfer.h"
#include "xmp_structure_internal.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
#include <vector>

namespace openmeta::detail {
namespace {

    struct TextGroup final {
        std::string_view keyword;
        std::string_view language;
        std::string_view text;
        uint32_t entry_count() const noexcept
        {
            return language.empty() ? 1U : 2U;
        }
    };

    // Names and languages borrow the original chunk. After validation, text
    // borrows the decoded snapshot so compressed chunks need no second decoder.
    struct WireTextGroup final {
        TextGroup value;
        std::string_view translated;
        bool utf8           = false;
        size_t chunk_offset = 0U;
        size_t chunk_size   = 0U;
    };

    struct PngLayout final {
        size_t first_idat       = 0U;
        size_t text_before_idat = 0U;
        bool unsafe_cabx        = false;
        std::vector<WireTextGroup> text_groups;
    };

    static constexpr std::array<std::byte, 8U> kPngSignature = {
        std::byte { 0x89U }, std::byte { 'P' },   std::byte { 'N' },
        std::byte { 'G' },   std::byte { 0x0DU }, std::byte { 0x0AU },
        std::byte { 0x1AU }, std::byte { 0x0AU },
    };

    static uint8_t u8(std::byte value) noexcept
    {
        return std::to_integer<uint8_t>(value);
    }

    static uint32_t u32be(std::span<const std::byte> bytes,
                          size_t offset) noexcept
    {
        return (static_cast<uint32_t>(u8(bytes[offset])) << 24U)
               | (static_cast<uint32_t>(u8(bytes[offset + 1U])) << 16U)
               | (static_cast<uint32_t>(u8(bytes[offset + 2U])) << 8U)
               | static_cast<uint32_t>(u8(bytes[offset + 3U]));
    }

    static uint32_t fourcc(char a, char b, char c, char d) noexcept
    {
        return (static_cast<uint32_t>(static_cast<uint8_t>(a)) << 24U)
               | (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 16U)
               | (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 8U)
               | static_cast<uint32_t>(static_cast<uint8_t>(d));
    }

    static std::string_view arena_string(const ByteArena& arena,
                                         ByteSpan span) noexcept
    {
        const std::span<const std::byte> bytes = arena.span(span);
        return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
    }

    static bool same_identity(const TextGroup& left,
                              const TextGroup& right) noexcept
    {
        return left.keyword == right.keyword
               && xmp_structure_language_equal(left.language, right.language);
    }

    static bool collect_groups(const MetaStore& requested,
                               std::vector<TextGroup>* groups,
                               bool mixed) noexcept
    {
        if (!groups || !requested.is_finalized()) {
            return false;
        }
        groups->clear();
        const auto entries = requested.entries();
        groups->reserve(entries.size());
        size_t index = 0U;
        while (index < entries.size()) {
            const Entry& first = entries[index];
            if (first.key.kind != MetaKeyKind::PngText) {
                if (!mixed)
                    return false;
                ++index;
                continue;
            }
            const std::string_view keyword
                = arena_string(requested.arena(),
                               first.key.data.png_text.keyword);
            const std::string_view field
                = arena_string(requested.arena(),
                               first.key.data.png_text.field);
            if (keyword.empty() || keyword.size() > 79U
                || keyword.find('\0') != std::string_view::npos) {
                return false;
            }
            TextGroup group;
            group.keyword     = keyword;
            size_t text_index = index;
            if (field == "language") {
                if (index + 1U >= entries.size()) {
                    return false;
                }
                const Entry& text_entry = entries[index + 1U];
                if (text_entry.key.kind != MetaKeyKind::PngText
                    || arena_string(requested.arena(),
                                    text_entry.key.data.png_text.keyword)
                           != keyword
                    || arena_string(requested.arena(),
                                    text_entry.key.data.png_text.field)
                           != "text"
                    || first.value.kind != MetaValueKind::Text
                    || first.value.text_encoding != TextEncoding::Ascii) {
                    return false;
                }
                const auto language = requested.arena().span(
                    first.value.data.span);
                group.language
                    = { reinterpret_cast<const char*>(language.data()),
                        language.size() };
                if (group.language.empty()) {
                    return false;
                }
                text_index = index + 1U;
            } else if (field != "text") {
                return false;
            }
            const MetaValue& value = entries[text_index].value;
            if (value.kind != MetaValueKind::Text
                || (value.text_encoding != TextEncoding::Ascii
                    && value.text_encoding != TextEncoding::Utf8)) {
                return false;
            }
            const auto text = requested.arena().span(value.data.span);
            group.text      = { reinterpret_cast<const char*>(text.data()),
                                text.size() };
            groups->push_back(group);
            index = text_index + 1U;
        }
        return true;
    }

    static bool nul_string(std::span<const std::byte> bytes, size_t start,
                           size_t* end) noexcept
    {
        if (!end || start > bytes.size()) {
            return false;
        }
        size_t index = start;
        while (index < bytes.size() && u8(bytes[index]) != 0U) {
            ++index;
        }
        if (index == bytes.size()) {
            return false;
        }
        *end = index;
        return true;
    }

    static bool parse_text_chunk(uint32_t type, std::span<const std::byte> data,
                                 WireTextGroup* group, bool* is_xmp) noexcept
    {
        if (!group || !is_xmp) {
            return false;
        }
        size_t keyword_end = 0U;
        if (!nul_string(data, 0U, &keyword_end) || keyword_end == 0U
            || keyword_end > 79U) {
            return false;
        }
        // The common PNG scanner also checks printable Latin-1 and spacing.
        group->value.keyword = { reinterpret_cast<const char*>(data.data()),
                                 keyword_end };
        *is_xmp              = false;
        if (type == fourcc('t', 'E', 'X', 't')) {
            return true;
        }
        const size_t after_keyword = keyword_end + 1U;
        if (type == fourcc('z', 'T', 'X', 't')) {
            return after_keyword + 1U < data.size()
                   && u8(data[after_keyword]) == 0U;
        }
        if (type != fourcc('i', 'T', 'X', 't')
            || after_keyword + 2U > data.size()) {
            return false;
        }
        const uint8_t compressed = u8(data[after_keyword]);
        if (compressed > 1U || u8(data[after_keyword + 1U]) != 0U) {
            return false;
        }
        size_t language_end = 0U;
        if (!nul_string(data, after_keyword + 2U, &language_end)) {
            return false;
        }
        const size_t translated_start = language_end + 1U;
        size_t translated_end         = 0U;
        if (!nul_string(data, translated_start, &translated_end)) {
            return false;
        }
        const std::string_view language(reinterpret_cast<const char*>(
                                            data.data() + after_keyword + 2U),
                                        language_end - (after_keyword + 2U));
        if (!language.empty() && !xmp_structure_language_valid(language))
            return false;
        const std::string_view translated(reinterpret_cast<const char*>(
                                              data.data() + translated_start),
                                          translated_end - translated_start);
        const size_t text_start = translated_end + 1U;
        if (compressed != 0U && text_start == data.size()) {
            return false;
        }
        group->value.language = language;
        group->translated     = translated;
        group->utf8           = true;
        if (!translated.empty()
            && !metadata_logical_text_is_valid(translated)) {
            return false;
        }
        *is_xmp = group->value.keyword == "XML:com.adobe.xmp";
        if (compressed == 0U && *is_xmp) {
            const std::string_view text(reinterpret_cast<const char*>(
                                            data.data() + text_start),
                                        data.size() - text_start);
            if (!metadata_logical_text_is_valid(text)) {
                return false;
            }
        }
        return true;
    }

    static bool valid_ihdr(std::span<const std::byte> data, uint8_t* color_out,
                           uint8_t* depth_out) noexcept
    {
        if (data.size() != 13U || !color_out || !depth_out) {
            return false;
        }
        const uint32_t width      = u32be(data, 0U);
        const uint32_t height     = u32be(data, 4U);
        const uint8_t depth       = u8(data[8U]);
        const uint8_t color       = u8(data[9U]);
        const uint8_t compression = u8(data[10U]);
        const uint8_t filter      = u8(data[11U]);
        const uint8_t interlace   = u8(data[12U]);
        bool valid_depth          = false;
        if (color == 0U) {
            valid_depth = depth == 1U || depth == 2U || depth == 4U
                          || depth == 8U || depth == 16U;
        } else if (color == 2U || color == 4U || color == 6U) {
            valid_depth = depth == 8U || depth == 16U;
        } else if (color == 3U) {
            valid_depth = depth == 1U || depth == 2U || depth == 4U
                          || depth == 8U;
        }
        if (width == 0U || height == 0U || width > 0x7FFFFFFFU
            || height > 0x7FFFFFFFU || !valid_depth || compression != 0U
            || filter != 0U || interlace > 1U) {
            return false;
        }
        *color_out = color;
        *depth_out = depth;
        return true;
    }

    static bool scan_png(std::span<const std::byte> input,
                         PngLayout* layout) noexcept
    {
        if (!layout || input.size() < kPngSignature.size()) {
            return false;
        }
        for (size_t index = 0U; index < kPngSignature.size(); ++index) {
            if (input[index] != kPngSignature[index]) {
                return false;
            }
        }
        size_t offset       = kPngSignature.size();
        uint8_t color       = 0U;
        uint8_t depth       = 0U;
        bool saw_ihdr       = false;
        bool saw_plte       = false;
        bool saw_trns       = false;
        bool saw_idat       = false;
        bool left_idat      = false;
        bool saw_iend       = false;
        uint64_t idat_bytes = 0U;
        while (offset < input.size()) {
            if (input.size() - offset < 12U) {
                return false;
            }
            const uint32_t length  = u32be(input, offset);
            const uint64_t total64 = static_cast<uint64_t>(length) + 12U;
            if (length > 0x7FFFFFFFU || total64 > input.size() - offset) {
                return false;
            }
            const size_t total = static_cast<size_t>(total64);
            const auto chunk   = input.subspan(offset, total);
            if (!gps_edit_internal::valid_png_crc(chunk)) {
                return false;
            }
            const uint32_t type = u32be(input, offset + 4U);
            for (size_t index = 4U; index < 8U; ++index) {
                const uint8_t value = u8(input[offset + index]);
                if (!((value >= 'A' && value <= 'Z')
                      || (value >= 'a' && value <= 'z'))) {
                    return false;
                }
            }
            if ((u8(input[offset + 6U]) & 0x20U) != 0U) {
                return false;
            }
            const auto data = input.subspan(offset + 8U, length);
            if (type == fourcc('c', 'a', 'B', 'X')) {
                layout->unsafe_cabx = true;
            }
            if (!saw_ihdr) {
                if (type != fourcc('I', 'H', 'D', 'R')
                    || !valid_ihdr(data, &color, &depth)) {
                    return false;
                }
                saw_ihdr = true;
            } else if (type == fourcc('I', 'H', 'D', 'R')) {
                return false;
            }
            if ((u8(input[offset + 4U]) & 0x20U) == 0U
                && type != fourcc('I', 'H', 'D', 'R')
                && type != fourcc('P', 'L', 'T', 'E')
                && type != fourcc('I', 'D', 'A', 'T')
                && type != fourcc('I', 'E', 'N', 'D')) {
                return false;
            }
            if (type == fourcc('P', 'L', 'T', 'E')) {
                if (saw_plte || saw_trns || saw_idat || data.empty()
                    || data.size() > 768U || data.size() % 3U != 0U
                    || color == 0U || color == 4U) {
                    return false;
                }
                const size_t entries = data.size() / 3U;
                if (color == 3U && entries > (size_t { 1U } << depth)) {
                    return false;
                }
                saw_plte = true;
            }
            if (type == fourcc('t', 'R', 'N', 'S')) {
                if (saw_trns || saw_idat || (color == 3U && !saw_plte)) {
                    return false;
                }
                saw_trns = true;
            }
            if (type == fourcc('t', 'E', 'X', 't')
                || type == fourcc('z', 'T', 'X', 't')
                || type == fourcc('i', 'T', 'X', 't')) {
                WireTextGroup group;
                bool xmp = false;
                if (!parse_text_chunk(type, data, &group, &xmp)) {
                    return false;
                }
                if (!xmp) {
                    if (layout->text_groups.size() >= kMaxContainerBlocks)
                        return false;
                    group.chunk_offset = offset;
                    group.chunk_size   = total;
                    layout->text_groups.push_back(group);
                    if (!saw_idat) {
                        ++layout->text_before_idat;
                    }
                }
            }
            if (type == fourcc('I', 'D', 'A', 'T')) {
                if (left_idat) {
                    return false;
                }
                if (!saw_idat) {
                    layout->first_idat = offset;
                }
                saw_idat = true;
                idat_bytes += length;
            } else if (saw_idat && !left_idat
                       && type != fourcc('I', 'E', 'N', 'D')) {
                left_idat = true;
            }
            if (type == fourcc('I', 'E', 'N', 'D')) {
                if (length != 0U || !saw_idat || idat_bytes == 0U
                    || (color == 3U && !saw_plte)
                    || offset + total != input.size()) {
                    return false;
                }
                saw_iend = true;
                break;
            }
            offset += total;
        }
        return saw_ihdr && saw_idat && saw_iend;
    }

    // Require the same sequence of complete text groups as the wire scan. The
    // ordinary reader may omit a chunk if it cannot decompress its text.
    static bool match_decoded_text(const MetaStore& store,
                                   PngLayout* layout) noexcept
    {
        size_t index  = 0U;
        uint32_t part = 0U;
        BlockId block = kInvalidBlockId;
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::PngText)
                continue;
            if (index == layout->text_groups.size()
                || entry.value.kind != MetaValueKind::Text
                || any(entry.flags,
                       EntryFlags::Unreadable | EntryFlags::Truncated))
                return false;
            auto& wire      = layout->text_groups[index];
            const auto& key = entry.key.data.png_text;
            if (arena_string(store.arena(), key.keyword) != wire.value.keyword)
                return false;
            if (part == 0U)
                block = entry.origin.block;
            else if (block != entry.origin.block)
                return false;
            const auto field          = arena_string(store.arena(), key.field);
            const auto text           = arena_string(store.arena(),
                                                     entry.value.data.span);
            const auto language_count = static_cast<uint32_t>(
                !wire.value.language.empty());
            if (part < language_count) {
                if (field != "language" || text != wire.value.language)
                    return false;
                ++part;
            } else if (part == language_count && !wire.translated.empty()) {
                if (field != "translated_keyword" || text != wire.translated)
                    return false;
                ++part;
            } else {
                if (field != "text"
                    || wire.utf8
                           != (entry.value.text_encoding == TextEncoding::Utf8)
                    || (wire.utf8 && !metadata_logical_text_is_valid(text))
                    || (!wire.utf8 && text.find('\0') != std::string_view::npos))
                    return false;
                wire.value.text = text;
                ++index;
                part = 0U;
            }
        }
        return index == layout->text_groups.size();
    }

    static bool latin1_equals_utf8(std::string_view latin1,
                                   std::string_view utf8) noexcept
    {
        size_t expected = 0U;
        for (const char character : latin1) {
            const uint8_t value = static_cast<uint8_t>(
                static_cast<unsigned char>(character));
            if (value < 0x80U) {
                if (expected >= utf8.size()
                    || static_cast<unsigned char>(utf8[expected]) != value) {
                    return false;
                }
                ++expected;
            } else {
                if (expected + 1U >= utf8.size()
                    || static_cast<unsigned char>(utf8[expected])
                           != static_cast<unsigned char>(0xC0U | (value >> 6U))
                    || static_cast<unsigned char>(utf8[expected + 1U])
                           != static_cast<unsigned char>(0x80U
                                                         | (value & 0x3FU))) {
                    return false;
                }
                expected += 2U;
            }
        }
        return expected == utf8.size();
    }

    static bool text_equal(const WireTextGroup& existing,
                           const TextGroup& requested) noexcept
    {
        return existing.utf8
                   ? existing.value.text == requested.text
                   : latin1_equals_utf8(existing.value.text, requested.text);
    }

    static void append_text(std::vector<std::byte>* bytes,
                            std::string_view text)
    {
        if (!text.empty()) {
            const auto raw = std::as_bytes(std::span(text));
            bytes->insert(bytes->end(), raw.begin(), raw.end());
        }
    }

    // Every field passed named creation's per-name, per-value and total budgets.
    static bool encode_groups(std::span<const TextGroup> groups,
                              std::vector<std::byte>* output) noexcept
    {
        size_t size = 0U;
        for (const auto& group : groups) {
            // Length, type, CRC and five iTXt header/separator bytes.
            size += 17U + group.keyword.size() + group.language.size()
                    + group.text.size();
        }
        output->reserve(size);
        std::vector<std::byte> payload;
        std::vector<std::byte> frame;
        for (const auto& group : groups) {
            payload.clear();
            payload.reserve(group.keyword.size() + group.language.size()
                            + group.text.size() + 5U);
            append_text(&payload, group.keyword);
            payload.insert(payload.end(), 3U,
                           std::byte { 0U });  // NUL, flag, method
            append_text(&payload, group.language);
            payload.insert(payload.end(), 2U,
                           std::byte { 0U });  // NUL, no translation
            append_text(&payload, group.text);
            if (!gps_edit_internal::serialize_carrier(ContainerFormat::Png,
                                                      ContainerBlockKind::Text,
                                                      {}, payload, &frame))
                return false;
            output->insert(output->end(), frame.begin(), frame.end());
        }
        return output->size() == size;
    }

    // Decide occupancy by keyword and language first. Filtering in a second
    // pass keeps interleaved Collection occurrences in the caller's order.
    static bool select_additions(std::span<const TextGroup> requested,
                                 std::span<const WireTextGroup> existing,
                                 bool synchronize, uint32_t* preserved,
                                 std::vector<TextGroup>* additions)
    {
        enum class State : uint8_t { Unchecked, Add, Keep };
        std::vector<State> states(requested.size(), State::Unchecked);
        std::vector<size_t> members;
        for (size_t i = 0U; i < requested.size(); ++i) {
            if (states[i] != State::Unchecked)
                continue;
            members.clear();
            for (size_t j = i; j < requested.size(); ++j) {
                if (same_identity(requested[i], requested[j]))
                    members.push_back(j);
            }
            size_t matched = 0U;
            for (const auto& current : existing) {
                if (!same_identity(requested[i], current.value))
                    continue;
                if (synchronize
                    && (matched >= members.size()
                        || !text_equal(current, requested[members[matched]])))
                    return false;
                ++matched;
                *preserved += current.value.entry_count()
                              + static_cast<uint32_t>(
                                  !current.translated.empty());
            }
            if (synchronize && matched != 0U && matched != members.size())
                return false;
            for (const auto id : members)
                states[id] = matched == 0U ? State::Add : State::Keep;
        }
        additions->reserve(requested.size());
        for (size_t i = 0U; i < requested.size(); ++i)
            if (states[i] == State::Add)
                additions->push_back(requested[i]);
        return true;
    }

    static TextGroup text_group(const NamedPngTextEdit& edit) noexcept
    {
        return { edit.keyword, edit.language, edit.text };
    }

    static bool same_identity(const NamedPngTextEdit& left,
                              const NamedPngTextEdit& right) noexcept
    {
        return same_identity(text_group(left), text_group(right));
    }

    static bool same_identity(const NamedPngTextEdit& left,
                              const WireTextGroup& right) noexcept
    {
        return same_identity(text_group(left), right.value);
    }

    static bool
    named_edit_shape_is_valid(MetadataNamedEditMode mode,
                              std::span<const NamedPngTextEdit> fields) noexcept
    {
        if (fields.empty() || mode > MetadataNamedEditMode::Append)
            return false;
        for (const NamedPngTextEdit& field : fields) {
            if (field.keyword.empty() || field.keyword.size() > 79U
                || field.keyword.find('\0') != std::string_view::npos
                || (!field.language.empty()
                    && !xmp_structure_language_valid(field.language))
                || field.text.find('\0') != std::string_view::npos
                || !metadata_logical_text_is_valid(field.text)
                || (mode == MetadataNamedEditMode::Remove
                    && !field.text.empty())) {
                return false;
            }
        }
        return true;
    }

    static bool
    request_contains_identity(std::span<const NamedPngTextEdit> fields,
                              const WireTextGroup& candidate) noexcept
    {
        return std::any_of(fields.begin(), fields.end(),
                           [&candidate](const NamedPngTextEdit& field) {
                               return same_identity(field, candidate);
                           });
    }

    static bool
    wire_text_sequence_matches(std::span<const WireTextGroup> actual,
                               std::span<const WireTextGroup> expected) noexcept
    {
        if (actual.size() != expected.size())
            return false;
        for (size_t i = 0U; i < actual.size(); ++i) {
            if (!same_identity(actual[i].value, expected[i].value)
                || actual[i].value.text != expected[i].value.text
                || actual[i].translated != expected[i].translated
                || actual[i].utf8 != expected[i].utf8) {
                return false;
            }
        }
        return true;
    }

}  // namespace

TransferStatus
check_png_creation_layout(std::span<const std::byte> input) noexcept
{
    PngLayout layout;
    if (!scan_png(input, &layout))
        return TransferStatus::Malformed;
    return layout.unsafe_cabx ? TransferStatus::UnsafeData : TransferStatus::Ok;
}

bool
serialize_png_text_chunks(const MetaStore& requested,
                          std::vector<std::byte>* output) noexcept
{
    if (!output) {
        return false;
    }
    std::vector<TextGroup> groups;
    if (!collect_groups(requested, &groups, false)) {
        return false;
    }
    std::vector<std::byte> staged;
    if (!encode_groups(groups, &staged))
        return false;
    *output = std::move(staged);
    return true;
}

MetadataCreateOnlyResult
create_png_text_only(std::span<const std::byte> input,
                     const MetaStore& requested, bool synchronize,
                     std::vector<std::byte>* output) noexcept
{
    MetadataCreateOnlyResult result;
    if (!output) {
        result.status = MetadataCreateOnlyStatus::NullOutput;
        return result;
    }
    std::vector<TextGroup> requested_groups;
    if (!collect_groups(requested, &requested_groups, true)) {
        result.status          = MetadataCreateOnlyStatus::IncompatibleMetadata;
        result.transfer_status = TransferStatus::Unsupported;
        return result;
    }
    PngLayout layout;
    if (!scan_png(input, &layout)) {
        result.status          = MetadataCreateOnlyStatus::InputReadFailed;
        result.transfer_status = TransferStatus::Malformed;
        return result;
    }
    if (layout.unsafe_cabx) {
        result.status          = MetadataCreateOnlyStatus::UnsafeCarrier;
        result.transfer_status = TransferStatus::UnsafeData;
        return result;
    }
    const ReadTransferSourceSnapshotBytesResult read
        = read_transfer_source_snapshot_bytes(input);
    if (read.status != TransferStatus::Ok) {
        result.status          = MetadataCreateOnlyStatus::InputReadFailed;
        result.transfer_status = read.status;
        return result;
    }
    if (!match_decoded_text(read.snapshot.store, &layout)) {
        result.status          = MetadataCreateOnlyStatus::InputReadFailed;
        result.transfer_status = TransferStatus::Malformed;
        return result;
    }
    std::vector<TextGroup> additions;
    uint32_t preserved = 0U;
    if (!select_additions(requested_groups, layout.text_groups, synchronize,
                          &preserved, &additions)) {
        result.status          = MetadataCreateOnlyStatus::IncompatibleMetadata;
        result.transfer_status = TransferStatus::Unsupported;
        return result;
    }
    if (additions.empty()) {
        std::vector<std::byte> copy(input.begin(), input.end());
        *output          = std::move(copy);
        result.preserved = preserved;
        return result;
    }
    std::vector<std::byte> inserted;
    std::vector<std::byte> staged;
    if (!encode_groups(additions, &inserted)
        || input.size() > staged.max_size() - inserted.size()) {
        result.status          = MetadataCreateOnlyStatus::EditFailed;
        result.transfer_status = TransferStatus::LimitExceeded;
        return result;
    }
    staged.reserve(input.size() + inserted.size());
    const auto idat = input.begin()
                      + static_cast<std::ptrdiff_t>(layout.first_idat);
    staged.insert(staged.end(), input.begin(), idat);
    staged.insert(staged.end(), inserted.begin(), inserted.end());
    staged.insert(staged.end(), idat, input.end());

    PngLayout verified_layout;
    const ReadTransferSourceSnapshotBytesResult verified
        = read_transfer_source_snapshot_bytes(staged);
    if (!scan_png(staged, &verified_layout)
        || verified.status != TransferStatus::Ok
        || !match_decoded_text(verified.snapshot.store, &verified_layout)) {
        result.status          = MetadataCreateOnlyStatus::VerificationFailed;
        result.transfer_status = verified.status == TransferStatus::Ok
                                     ? TransferStatus::Malformed
                                     : verified.status;
        return result;
    }
    if (verified_layout.text_groups.size()
            != layout.text_groups.size() + additions.size()
        || verified_layout.text_before_idat
               != layout.text_before_idat + additions.size()) {
        result.status          = MetadataCreateOnlyStatus::VerificationFailed;
        result.transfer_status = TransferStatus::UnsafeData;
        return result;
    }
    for (size_t index = 0U; index < additions.size(); ++index) {
        const WireTextGroup& actual
            = verified_layout.text_groups[layout.text_before_idat + index];
        const TextGroup& expected = additions[index];
        if (!same_identity(actual.value, expected)
            || actual.value.text != expected.text || !actual.utf8) {
            result.status = MetadataCreateOnlyStatus::VerificationFailed;
            result.transfer_status = TransferStatus::UnsafeData;
            return result;
        }
    }
    const size_t suffix_start = layout.first_idat + inserted.size();
    if (!std::equal(input.begin(), idat, staged.begin())
        || !std::equal(idat, input.end(),
                       staged.begin()
                           + static_cast<std::ptrdiff_t>(suffix_start))) {
        result.status          = MetadataCreateOnlyStatus::VerificationFailed;
        result.transfer_status = TransferStatus::UnsafeData;
        return result;
    }
    *output          = std::move(staged);
    result.preserved = preserved;
    for (const auto& group : additions)
        result.created += group.entry_count();
    return result;
}

MetadataNamedEditResult
edit_png_text(std::span<const std::byte> input, MetadataNamedEditMode mode,
              std::span<const NamedPngTextEdit> fields,
              std::vector<std::byte>* output) noexcept
{
    MetadataNamedEditResult result;
    if (!output) {
        result.status = MetadataNamedEditStatus::NullOutput;
        return result;
    }
    if (!named_edit_shape_is_valid(mode, fields)) {
        result.status          = MetadataNamedEditStatus::InvalidRequest;
        result.transfer_status = TransferStatus::Unsupported;
        return result;
    }

    PngLayout layout;
    if (!scan_png(input, &layout)) {
        result.status          = MetadataNamedEditStatus::InputReadFailed;
        result.transfer_status = TransferStatus::Malformed;
        return result;
    }
    if (layout.unsafe_cabx) {
        result.status          = MetadataNamedEditStatus::UnsafeCarrier;
        result.transfer_status = TransferStatus::UnsafeData;
        return result;
    }
    const ReadTransferSourceSnapshotBytesResult read
        = read_transfer_source_snapshot_bytes(input);
    if (read.status != TransferStatus::Ok) {
        result.status          = MetadataNamedEditStatus::InputReadFailed;
        result.transfer_status = read.status;
        return result;
    }
    if (!match_decoded_text(read.snapshot.store, &layout)) {
        result.status          = MetadataNamedEditStatus::InputReadFailed;
        result.transfer_status = TransferStatus::Malformed;
        return result;
    }

    // Resolve preconditions once per exact keyword/language identity. Each
    // request element remains a wire occurrence in caller order.
    for (size_t i = 0U; i < fields.size(); ++i) {
        bool first = true;
        for (size_t prior = 0U; prior < i; ++prior) {
            if (same_identity(fields[prior], fields[i])) {
                first = false;
                break;
            }
        }
        if (!first)
            continue;

        const size_t occupied = static_cast<size_t>(
            std::count_if(layout.text_groups.begin(), layout.text_groups.end(),
                          [&fields, i](const WireTextGroup& group) {
                              return same_identity(fields[i], group);
                          }));
        if (mode == MetadataNamedEditMode::Add && occupied != 0U) {
            result.status       = MetadataNamedEditStatus::AlreadyExists;
            result.failed_field = fields[i].field;
            return result;
        }
        if ((mode == MetadataNamedEditMode::Replace
             || mode == MetadataNamedEditMode::Remove)
            && occupied == 0U) {
            result.status       = MetadataNamedEditStatus::Missing;
            result.failed_field = fields[i].field;
            return result;
        }
    }

    std::vector<bool> remove_group(layout.text_groups.size(), false);
    size_t removed_count = 0U;
    if (mode == MetadataNamedEditMode::Replace
        || mode == MetadataNamedEditMode::Remove) {
        for (size_t i = 0U; i < layout.text_groups.size(); ++i) {
            remove_group[i] = request_contains_identity(fields,
                                                        layout.text_groups[i]);
            removed_count += static_cast<size_t>(remove_group[i]);
        }
    }

    std::vector<TextGroup> additions;
    if (mode != MetadataNamedEditMode::Remove) {
        additions.reserve(fields.size());
        for (const NamedPngTextEdit& field : fields)
            additions.push_back(text_group(field));
    }
    if (removed_count > std::numeric_limits<uint32_t>::max()
        || additions.size() > std::numeric_limits<uint32_t>::max()) {
        result.status          = MetadataNamedEditStatus::EditFailed;
        result.transfer_status = TransferStatus::LimitExceeded;
        return result;
    }

    std::vector<std::byte> inserted;
    if (!encode_groups(additions, &inserted)) {
        result.status          = MetadataNamedEditStatus::EditFailed;
        result.transfer_status = TransferStatus::LimitExceeded;
        return result;
    }

    size_t insertion_offset = layout.first_idat;
    if (mode == MetadataNamedEditMode::Replace) {
        for (size_t i = 0U; i < remove_group.size(); ++i) {
            if (remove_group[i]) {
                insertion_offset = layout.text_groups[i].chunk_offset;
                break;
            }
        }
    } else if (mode == MetadataNamedEditMode::Append) {
        bool found_existing      = false;
        size_t last_existing_end = 0U;
        for (const WireTextGroup& group : layout.text_groups) {
            if (request_contains_identity(fields, group)) {
                found_existing    = true;
                last_existing_end = std::max(last_existing_end,
                                             group.chunk_offset
                                                 + group.chunk_size);
            }
        }
        insertion_offset = found_existing ? last_existing_end
                                          : layout.first_idat;
    }

    const size_t removed_bytes = [&remove_group, &layout]() noexcept {
        size_t total = 0U;
        for (size_t i = 0U; i < remove_group.size(); ++i) {
            if (remove_group[i])
                total += layout.text_groups[i].chunk_size;
        }
        return total;
    }();
    if (removed_bytes > input.size()) {
        result.status          = MetadataNamedEditStatus::EditFailed;
        result.transfer_status = TransferStatus::Malformed;
        return result;
    }
    const size_t retained_bytes = input.size() - removed_bytes;
    std::vector<std::byte> staged;
    if (retained_bytes > staged.max_size()
        || inserted.size() > staged.max_size() - retained_bytes) {
        result.status          = MetadataNamedEditStatus::EditFailed;
        result.transfer_status = TransferStatus::LimitExceeded;
        return result;
    }
    const size_t expected_staged_size = retained_bytes + inserted.size();
    staged.reserve(expected_staged_size);

    auto append_input = [&staged, input](size_t begin, size_t end) {
        if (begin <= end && end <= input.size())
            staged.insert(staged.end(),
                          input.begin() + static_cast<std::ptrdiff_t>(begin),
                          input.begin() + static_cast<std::ptrdiff_t>(end));
    };
    size_t cursor      = 0U;
    bool inserted_once = mode == MetadataNamedEditMode::Remove;
    for (size_t i = 0U; i < remove_group.size(); ++i) {
        if (!remove_group[i])
            continue;
        const WireTextGroup& group = layout.text_groups[i];
        if (!inserted_once && insertion_offset <= group.chunk_offset) {
            append_input(cursor, insertion_offset);
            staged.insert(staged.end(), inserted.begin(), inserted.end());
            cursor        = insertion_offset;
            inserted_once = true;
        }
        append_input(cursor, group.chunk_offset);
        cursor = group.chunk_offset + group.chunk_size;
    }
    if (!inserted_once) {
        append_input(cursor, insertion_offset);
        staged.insert(staged.end(), inserted.begin(), inserted.end());
        cursor = insertion_offset;
    }
    append_input(cursor, input.size());
    if (staged.size() != expected_staged_size) {
        result.status          = MetadataNamedEditStatus::EditFailed;
        result.transfer_status = TransferStatus::Malformed;
        return result;
    }

    std::vector<WireTextGroup> expected;
    expected.reserve(layout.text_groups.size() - removed_count
                     + additions.size());
    bool expected_inserted      = mode == MetadataNamedEditMode::Remove;
    size_t expected_before_idat = 0U;
    const auto append_expected_additions = [&]() {
        for (const TextGroup& addition : additions)
            expected.push_back({ addition, {}, true, 0U, 0U });
        if (insertion_offset <= layout.first_idat)
            expected_before_idat += additions.size();
    };
    for (size_t i = 0U; i < layout.text_groups.size(); ++i) {
        const WireTextGroup& group = layout.text_groups[i];
        if (!expected_inserted && insertion_offset <= group.chunk_offset) {
            append_expected_additions();
            expected_inserted = true;
        }
        if (!remove_group[i]) {
            expected.push_back(group);
            if (group.chunk_offset < layout.first_idat)
                ++expected_before_idat;
        }
    }
    if (!expected_inserted)
        append_expected_additions();

    PngLayout verified_layout;
    const ReadTransferSourceSnapshotBytesResult verified
        = read_transfer_source_snapshot_bytes(staged);
    if (!scan_png(staged, &verified_layout)
        || verified.status != TransferStatus::Ok
        || !match_decoded_text(verified.snapshot.store, &verified_layout)) {
        result.status          = MetadataNamedEditStatus::VerificationFailed;
        result.transfer_status = verified.status == TransferStatus::Ok
                                     ? TransferStatus::Malformed
                                     : verified.status;
        return result;
    }
    if (verified_layout.unsafe_cabx
        || verified_layout.text_before_idat != expected_before_idat
        || !wire_text_sequence_matches(verified_layout.text_groups, expected)) {
        result.status          = MetadataNamedEditStatus::VerificationFailed;
        result.transfer_status = TransferStatus::UnsafeData;
        return result;
    }

    *output        = std::move(staged);
    result.added   = static_cast<uint32_t>(additions.size());
    result.removed = static_cast<uint32_t>(removed_count);
    return result;
}

}  // namespace openmeta::detail
