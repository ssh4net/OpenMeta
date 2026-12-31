// SPDX-License-Identifier: Apache-2.0

#include "openmeta/metadata_template.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <new>
#include <utility>

namespace openmeta {
namespace {

    using Status = MetadataTemplateStatus;

    MetadataTemplateResult
    failure(Status status, std::size_t offset,
            uint32_t field = kInvalidMetadataCreationFieldIndex) noexcept
    {
        return { status, offset, field };
    }

    bool utf8_next(std::string_view source, std::size_t position,
                   std::size_t* next, uint32_t* codepoint) noexcept
    {
        if (position >= source.size())
            return false;
        const uint8_t first = static_cast<uint8_t>(source[position]);
        if (first < 0x80U) {
            *next      = position + 1U;
            *codepoint = first;
            return true;
        }
        std::size_t length = 0U;
        uint32_t value     = 0U;
        uint8_t second_min = 0x80U;
        uint8_t second_max = 0xbfU;
        if (first >= 0xc2U && first <= 0xdfU) {
            length = 2U;
            value  = first & 0x1fU;
        } else if (first >= 0xe0U && first <= 0xefU) {
            length = 3U;
            value  = first & 0x0fU;
            if (first == 0xe0U)
                second_min = 0xa0U;
            if (first == 0xedU)
                second_max = 0x9fU;
        } else if (first >= 0xf0U && first <= 0xf4U) {
            length = 4U;
            value  = first & 0x07U;
            if (first == 0xf0U)
                second_min = 0x90U;
            if (first == 0xf4U)
                second_max = 0x8fU;
        } else {
            return false;
        }
        if (source.size() - position < length)
            return false;
        const uint8_t second = static_cast<uint8_t>(source[position + 1U]);
        if (second < second_min || second > second_max)
            return false;
        value = (value << 6U) | (second & 0x3fU);
        for (std::size_t i = 2U; i < length; ++i) {
            const uint8_t byte = static_cast<uint8_t>(source[position + i]);
            if (byte < 0x80U || byte > 0xbfU)
                return false;
            value = (value << 6U) | (byte & 0x3fU);
        }
        *next      = position + length;
        *codepoint = value;
        return true;
    }

    std::size_t utf8_size(uint32_t codepoint) noexcept
    {
        if (codepoint <= 0x7fU)
            return 1U;
        if (codepoint <= 0x7ffU)
            return 2U;
        if (codepoint <= 0xffffU)
            return 3U;
        return 4U;
    }

    std::size_t utf8_write(uint32_t codepoint, char* output) noexcept
    {
        if (codepoint <= 0x7fU) {
            output[0] = static_cast<char>(codepoint);
            return 1U;
        }
        if (codepoint <= 0x7ffU) {
            output[0] = static_cast<char>(0xc0U | (codepoint >> 6U));
            output[1] = static_cast<char>(0x80U | (codepoint & 0x3fU));
            return 2U;
        }
        if (codepoint <= 0xffffU) {
            output[0] = static_cast<char>(0xe0U | (codepoint >> 12U));
            output[1] = static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3fU));
            output[2] = static_cast<char>(0x80U | (codepoint & 0x3fU));
            return 3U;
        }
        output[0] = static_cast<char>(0xf0U | (codepoint >> 18U));
        output[1] = static_cast<char>(0x80U | ((codepoint >> 12U) & 0x3fU));
        output[2] = static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3fU));
        output[3] = static_cast<char>(0x80U | (codepoint & 0x3fU));
        return 4U;
    }

    bool hex_value(char value, uint32_t* output) noexcept
    {
        if (value >= '0' && value <= '9')
            *output = static_cast<uint32_t>(value - '0');
        else if (value >= 'a' && value <= 'f')
            *output = static_cast<uint32_t>(value - 'a') + 10U;
        else if (value >= 'A' && value <= 'F')
            *output = static_cast<uint32_t>(value - 'A') + 10U;
        else
            return false;
        return true;
    }

    bool read_hex_quad(std::string_view source, std::size_t position,
                       uint32_t* value, std::size_t* error) noexcept
    {
        if (source.size() - position < 4U) {
            *error = source.size();
            return false;
        }
        uint32_t result = 0U;
        for (std::size_t i = 0U; i < 4U; ++i) {
            uint32_t digit = 0U;
            if (!hex_value(source[position + i], &digit)) {
                *error = position + i;
                return false;
            }
            result = (result << 4U) | digit;
        }
        *value = result;
        return true;
    }

    enum class StringStep : uint8_t { Value, End, Error };

    StringStep json_string_step(std::string_view source, std::size_t* cursor,
                                uint32_t* codepoint, Status* status,
                                std::size_t* error) noexcept
    {
        if (*cursor >= source.size()) {
            *status = Status::InvalidSyntax;
            *error  = source.size();
            return StringStep::Error;
        }
        const char value = source[*cursor];
        if (value == '"') {
            ++*cursor;
            return StringStep::End;
        }
        if (value == '\\') {
            const std::size_t slash = *cursor;
            ++*cursor;
            if (*cursor >= source.size()) {
                *status = Status::InvalidSyntax;
                *error  = source.size();
                return StringStep::Error;
            }
            const char escaped = source[(*cursor)++];
            switch (escaped) {
            case '"': *codepoint = '"'; return StringStep::Value;
            case '\\': *codepoint = '\\'; return StringStep::Value;
            case '/': *codepoint = '/'; return StringStep::Value;
            case 'b': *codepoint = '\b'; return StringStep::Value;
            case 'f': *codepoint = '\f'; return StringStep::Value;
            case 'n': *codepoint = '\n'; return StringStep::Value;
            case 'r': *codepoint = '\r'; return StringStep::Value;
            case 't': *codepoint = '\t'; return StringStep::Value;
            case 'u': {
                uint32_t first = 0U;
                if (!read_hex_quad(source, *cursor, &first, error)) {
                    *status = Status::InvalidSyntax;
                    return StringStep::Error;
                }
                *cursor += 4U;
                if (first >= 0xdc00U && first <= 0xdfffU) {
                    *status = Status::InvalidSyntax;
                    *error  = slash;
                    return StringStep::Error;
                }
                if (first >= 0xd800U && first <= 0xdbffU) {
                    if (source.size() - *cursor < 6U || source[*cursor] != '\\'
                        || source[*cursor + 1U] != 'u') {
                        *status = Status::InvalidSyntax;
                        *error  = *cursor;
                        return StringStep::Error;
                    }
                    uint32_t second = 0U;
                    if (!read_hex_quad(source, *cursor + 2U, &second, error)) {
                        *status = Status::InvalidSyntax;
                        return StringStep::Error;
                    }
                    if (second < 0xdc00U || second > 0xdfffU) {
                        *status = Status::InvalidSyntax;
                        *error  = *cursor + 2U;
                        return StringStep::Error;
                    }
                    *cursor += 6U;
                    *codepoint = 0x10000U + ((first - 0xd800U) << 10U)
                                 + (second - 0xdc00U);
                    return StringStep::Value;
                }
                *codepoint = first;
                return StringStep::Value;
            }
            default:
                *status = Status::InvalidSyntax;
                *error  = *cursor - 1U;
                return StringStep::Error;
            }
        }
        std::size_t next = 0U;
        uint32_t decoded = 0U;
        if (!utf8_next(source, *cursor, &next, &decoded)) {
            *status = Status::InvalidUtf8;
            *error  = *cursor;
            return StringStep::Error;
        }
        if (decoded < 0x20U) {
            *status = Status::InvalidSyntax;
            *error  = *cursor;
            return StringStep::Error;
        }
        *cursor    = next;
        *codepoint = decoded;
        return StringStep::Value;
    }

    MetadataTemplateResult json_scan_string(std::string_view source,
                                            std::size_t start, std::size_t* end,
                                            std::size_t* decoded_size) noexcept
    {
        if (start >= source.size() || source[start] != '"')
            return failure(Status::InvalidSyntax, start);
        std::size_t cursor = start + 1U;
        std::size_t length = 0U;
        while (cursor <= source.size()) {
            const std::size_t unit_start = cursor;
            uint32_t codepoint           = 0U;
            Status status                = Status::Ok;
            std::size_t error            = cursor;
            const StringStep step        = json_string_step(source, &cursor,
                                                            &codepoint, &status,
                                                            &error);
            if (step == StringStep::Error)
                return failure(status, error);
            if (step == StringStep::End) {
                *end          = cursor;
                *decoded_size = length;
                return {};
            }
            if (codepoint == 0U)
                return failure(Status::InvalidSyntax, unit_start);
            length += utf8_size(codepoint);
        }
        return failure(Status::InvalidSyntax, source.size());
    }

    bool json_strings_equal(std::string_view source, std::size_t left,
                            std::size_t right) noexcept
    {
        std::size_t a = left + 1U;
        std::size_t b = right + 1U;
        while (true) {
            uint32_t ca         = 0U;
            uint32_t cb         = 0U;
            Status status       = Status::Ok;
            std::size_t error   = 0U;
            const StringStep sa = json_string_step(source, &a, &ca, &status,
                                                   &error);
            const StringStep sb = json_string_step(source, &b, &cb, &status,
                                                   &error);
            if (sa != sb)
                return false;
            if (sa == StringStep::End)
                return true;
            if (sa != StringStep::Value || ca != cb)
                return false;
        }
    }

    bool json_string_equals_view(std::string_view source, std::size_t token,
                                 std::string_view value) noexcept
    {
        std::size_t cursor = token + 1U;
        std::size_t offset = 0U;
        while (true) {
            uint32_t codepoint    = 0U;
            Status status         = Status::Ok;
            std::size_t error     = 0U;
            const StringStep step = json_string_step(source, &cursor,
                                                     &codepoint, &status,
                                                     &error);
            if (step == StringStep::End)
                return offset == value.size();
            if (step != StringStep::Value)
                return false;
            char encoded[4] {};
            const std::size_t length = utf8_write(codepoint, encoded);
            if (length > value.size() - offset
                || std::memcmp(encoded, value.data() + offset, length) != 0)
                return false;
            offset += length;
        }
    }

    std::size_t json_decode_string(std::string_view source, std::size_t token,
                                   char* output) noexcept
    {
        std::size_t cursor  = token + 1U;
        std::size_t written = 0U;
        while (true) {
            uint32_t codepoint    = 0U;
            Status status         = Status::Ok;
            std::size_t error     = 0U;
            const StringStep step = json_string_step(source, &cursor,
                                                     &codepoint, &status,
                                                     &error);
            if (step != StringStep::Value)
                return written;
            written += utf8_write(codepoint, output + written);
        }
    }

    void json_skip_space(std::string_view source, std::size_t* cursor) noexcept
    {
        while (*cursor < source.size()) {
            const char value = source[*cursor];
            if (value != ' ' && value != '\t' && value != '\n' && value != '\r')
                return;
            ++*cursor;
        }
    }

    MetadataTemplateResult json_number(std::string_view source,
                                       std::size_t start,
                                       std::size_t* end) noexcept
    {
        std::size_t cursor = start;
        if (cursor < source.size() && source[cursor] == '-')
            ++cursor;
        if (cursor >= source.size())
            return failure(Status::InvalidSyntax, cursor);
        if (source[cursor] == '0') {
            ++cursor;
            if (cursor < source.size() && source[cursor] >= '0'
                && source[cursor] <= '9')
                return failure(Status::InvalidSyntax, cursor);
        } else if (source[cursor] >= '1' && source[cursor] <= '9') {
            do {
                ++cursor;
            } while (cursor < source.size() && source[cursor] >= '0'
                     && source[cursor] <= '9');
        } else {
            return failure(Status::InvalidSyntax, cursor);
        }
        if (cursor < source.size() && source[cursor] == '.') {
            ++cursor;
            const std::size_t digits = cursor;
            while (cursor < source.size() && source[cursor] >= '0'
                   && source[cursor] <= '9')
                ++cursor;
            if (cursor == digits)
                return failure(Status::InvalidSyntax, cursor);
        }
        if (cursor < source.size()
            && (source[cursor] == 'e' || source[cursor] == 'E')) {
            ++cursor;
            if (cursor < source.size()
                && (source[cursor] == '+' || source[cursor] == '-'))
                ++cursor;
            const std::size_t digits = cursor;
            while (cursor < source.size() && source[cursor] >= '0'
                   && source[cursor] <= '9')
                ++cursor;
            if (cursor == digits)
                return failure(Status::InvalidSyntax, cursor);
        }
        *end = cursor;
        return {};
    }

    // The first pass validates all records and measures the selected one.
    // The second pass fills exactly those buffers, without reallocating.
    struct OutputBuilder final {
        std::span<char> text;
        std::span<MetadataAssignment> assignments;

        void commit(std::size_t name_size, std::size_t value_size) noexcept
        {
            assignments.front() = { { text.data(), name_size },
                                    { text.data() + name_size, value_size } };
            text                = text.subspan(name_size + value_size);
            assignments         = assignments.subspan(1U);
        }
    };

    MetadataTemplateResult
    account_assignment(std::size_t name_size, std::size_t value_size,
                       uint32_t* count, std::size_t* text_size,
                       const OutputBuilder* output, std::size_t offset) noexcept
    {
        if (name_size == 0U)
            return failure(Status::InvalidShape, offset, *count);
        if (name_size > kMetadataNamedMaxNameBytes
            || value_size > kMetadataTemplateMaxValueBytes
            || *count >= kMetadataTemplateMaxFields
            || name_size + value_size
                   > kMetadataTemplateMaxTotalTextBytes - *text_size)
            return failure(Status::LimitExceeded, offset, *count);
        if (output
            && (output->assignments.empty()
                || name_size + value_size > output->text.size()))
            return failure(Status::InvalidSyntax, offset, *count);
        *text_size += name_size + value_size;
        ++*count;
        return {};
    }

    MetadataTemplateResult add_json_assignment(
        std::string_view source, std::size_t key, std::size_t name_size,
        std::size_t value_start, std::size_t value_end, bool value_is_string,
        std::size_t value_size, uint32_t* count, std::size_t* text_size,
        OutputBuilder* output, std::size_t error_offset) noexcept
    {
        const auto result = account_assignment(name_size, value_size, count,
                                               text_size, output, error_offset);
        if (!result.ok() || !output)
            return result;
        char* const name = output->text.data();
        json_decode_string(source, key, name);
        if (value_is_string) {
            json_decode_string(source, value_start, name + name_size);
        } else {
            std::memcpy(name + name_size, source.data() + value_start,
                        value_end - value_start);
        }
        output->commit(name_size, value_size);
        return {};
    }

    struct JsonRecordInfo final {
        std::size_t start          = 0U;
        std::size_t end            = 0U;
        std::size_t selector_token = 0U;
        uint32_t field_count       = 0U;
        std::size_t text_size      = 0U;
        bool has_selector          = false;
    };

    // Keys point into a bounded input. Generation numbers avoid clearing
    // the duplicate table for every record in a multi-image template.
    struct JsonKeySlot final {
        uint32_t hash       = 0U;
        uint32_t start      = 0U;
        uint32_t generation = 0U;
    };

    struct JsonSeenKeys final {
        static constexpr std::size_t capacity = 2U * kMetadataTemplateMaxFields;
        static_assert((capacity & (capacity - 1U)) == 0U);
        static_assert(kMetadataTemplateMaxInputBytes < UINT32_MAX);
        std::array<JsonKeySlot, capacity> slots {};
        uint32_t generation = 0U;
    };

    uint64_t json_string_hash(std::string_view source,
                              std::size_t token) noexcept
    {
        std::size_t cursor = token + 1U;
        uint64_t hash      = 14695981039346656037ULL;
        while (true) {
            uint32_t codepoint    = 0U;
            Status status         = Status::Ok;
            std::size_t error     = 0U;
            const StringStep step = json_string_step(source, &cursor,
                                                     &codepoint, &status,
                                                     &error);
            if (step != StringStep::Value)
                return hash;
            char encoded[4] {};
            const std::size_t length = utf8_write(codepoint, encoded);
            for (std::size_t i = 0U; i < length; ++i) {
                hash ^= static_cast<uint8_t>(encoded[i]);
                hash *= 1099511628211ULL;
            }
        }
    }

    bool json_key_duplicate(std::string_view source, std::size_t key,
                            JsonSeenKeys* seen) noexcept
    {
        const auto hash = static_cast<uint32_t>(json_string_hash(source, key));
        constexpr auto mask = JsonSeenKeys::capacity - 1U;
        std::size_t index   = hash & mask;
        for (std::size_t probe = 0U; probe < seen->slots.size(); ++probe) {
            JsonKeySlot& slot = seen->slots[index];
            if (slot.generation != seen->generation) {
                slot.hash       = hash;
                slot.start      = static_cast<uint32_t>(key);
                slot.generation = seen->generation;
                return false;
            }
            if (slot.hash == hash
                && json_strings_equal(source, key, slot.start))
                return true;
            index = (index + 1U) & mask;
        }
        return true;
    }

    MetadataTemplateResult json_parse_record(std::string_view source,
                                             std::size_t start,
                                             JsonRecordInfo* info,
                                             OutputBuilder* output,
                                             JsonSeenKeys* seen) noexcept
    {
        std::size_t cursor = start;
        json_skip_space(source, &cursor);
        if (cursor >= source.size() || source[cursor] != '{')
            return failure(Status::InvalidShape, cursor);
        info->start = cursor;
        ++cursor;
        json_skip_space(source, &cursor);
        ++seen->generation;
        uint32_t fields       = 0U;
        std::size_t text_size = 0U;
        if (cursor < source.size() && source[cursor] == '}') {
            return failure(Status::InvalidShape, cursor);
        }
        while (cursor < source.size()) {
            const std::size_t key = cursor;
            std::size_t key_end   = 0U;
            std::size_t name_size = 0U;
            MetadataTemplateResult scanned
                = json_scan_string(source, key, &key_end, &name_size);
            if (!scanned.ok())
                return scanned;
            if (json_key_duplicate(source, key, seen))
                return failure(Status::DuplicateKey, key, fields);
            cursor = key_end;
            json_skip_space(source, &cursor);
            if (cursor >= source.size() || source[cursor] != ':')
                return failure(Status::InvalidSyntax, cursor, fields);
            ++cursor;
            json_skip_space(source, &cursor);

            const bool is_selector = name_size == sizeof("SourceFile") - 1U
                                     && json_string_equals_view(source, key,
                                                                "SourceFile");
            if (is_selector) {
                if (cursor >= source.size() || source[cursor] != '"')
                    return failure(Status::InvalidShape, cursor, fields);
                std::size_t selector_end  = 0U;
                std::size_t selector_size = 0U;
                scanned = json_scan_string(source, cursor, &selector_end,
                                           &selector_size);
                if (!scanned.ok())
                    return scanned;
                info->has_selector   = true;
                info->selector_token = cursor;
                cursor               = selector_end;
            } else {
                if (cursor >= source.size())
                    return failure(Status::InvalidSyntax, cursor, fields);
                if (source[cursor] == '"') {
                    const std::size_t value_start = cursor;
                    std::size_t value_end         = 0U;
                    std::size_t value_size        = 0U;
                    scanned = json_scan_string(source, value_start, &value_end,
                                               &value_size);
                    if (!scanned.ok())
                        return scanned;
                    scanned = add_json_assignment(source, key, name_size,
                                                  value_start, value_end, true,
                                                  value_size, &fields,
                                                  &text_size, output, key);
                    if (!scanned.ok())
                        return scanned;
                    cursor = value_end;
                } else if (source[cursor] == '[') {
                    ++cursor;
                    json_skip_space(source, &cursor);
                    if (cursor >= source.size() || source[cursor] != '"')
                        return failure(Status::InvalidShape, cursor, fields);
                    while (true) {
                        const std::size_t value_start = cursor;
                        std::size_t value_end         = 0U;
                        std::size_t value_size        = 0U;
                        scanned = json_scan_string(source, value_start,
                                                   &value_end, &value_size);
                        if (!scanned.ok())
                            return scanned;
                        scanned = add_json_assignment(source, key, name_size,
                                                      value_start, value_end,
                                                      true, value_size, &fields,
                                                      &text_size, output, key);
                        if (!scanned.ok())
                            return scanned;
                        cursor = value_end;
                        json_skip_space(source, &cursor);
                        if (cursor < source.size() && source[cursor] == ',') {
                            ++cursor;
                            json_skip_space(source, &cursor);
                            if (cursor >= source.size()
                                || source[cursor] != '"')
                                return failure(Status::InvalidShape, cursor,
                                               fields);
                            continue;
                        }
                        if (cursor >= source.size() || source[cursor] != ']')
                            return failure(Status::InvalidSyntax, cursor,
                                           fields);
                        ++cursor;
                        break;
                    }
                } else if (source[cursor] == '-'
                           || (source[cursor] >= '0' && source[cursor] <= '9')) {
                    const std::size_t value_start = cursor;
                    std::size_t value_end         = 0U;
                    scanned = json_number(source, value_start, &value_end);
                    if (!scanned.ok())
                        return scanned;
                    scanned = add_json_assignment(source, key, name_size,
                                                  value_start, value_end, false,
                                                  value_end - value_start,
                                                  &fields, &text_size, output,
                                                  key);
                    if (!scanned.ok())
                        return scanned;
                    cursor = value_end;
                } else {
                    return failure(Status::InvalidShape, cursor, fields);
                }
            }
            json_skip_space(source, &cursor);
            if (cursor >= source.size())
                return failure(Status::InvalidSyntax, cursor, fields);
            if (source[cursor] == ',') {
                ++cursor;
                json_skip_space(source, &cursor);
                continue;
            }
            if (source[cursor] != '}')
                return failure(Status::InvalidSyntax, cursor, fields);
            if (fields == 0U)
                return failure(Status::InvalidShape, cursor);
            info->end         = cursor + 1U;
            info->field_count = fields;
            info->text_size   = text_size;
            return {};
        }
        return failure(Status::InvalidSyntax, source.size(), fields);
    }

    MetadataTemplateResult parse_json_content(
        std::string_view source, std::string_view source_file,
        std::unique_ptr<char[]>* text_storage,
        std::unique_ptr<MetadataAssignment[]>* assignments_storage,
        std::size_t* assignment_count) noexcept
    {
        std::size_t cursor = 0U;
        json_skip_space(source, &cursor);
        if (cursor >= source.size())
            return failure(Status::InvalidSyntax, cursor);

        JsonRecordInfo selected {};
        std::unique_ptr<JsonSeenKeys> seen(new (std::nothrow) JsonSeenKeys);
        if (!seen)
            return failure(Status::AllocationFailed, cursor);
        std::size_t records = 0U;
        std::size_t matches = 0U;
        const bool array    = source[cursor] == '[';
        if (!array && source[cursor] != '{')
            return failure(Status::InvalidShape, cursor);
        if (array) {
            ++cursor;
            json_skip_space(source, &cursor);
            if (cursor >= source.size() || source[cursor] != '{')
                return failure(Status::InvalidShape, cursor);
            while (true) {
                JsonRecordInfo record {};
                MetadataTemplateResult parsed
                    = json_parse_record(source, cursor, &record, nullptr,
                                        seen.get());
                if (!parsed.ok())
                    return parsed;
                const bool matches_source
                    = source_file.empty()
                          ? records == 0U
                          : record.has_selector
                                && json_string_equals_view(
                                    source, record.selector_token, source_file);
                if (matches_source) {
                    ++matches;
                    if (matches == 1U)
                        selected = record;
                }
                ++records;
                cursor = record.end;
                json_skip_space(source, &cursor);
                if (cursor < source.size() && source[cursor] == ',') {
                    ++cursor;
                    json_skip_space(source, &cursor);
                    if (cursor >= source.size() || source[cursor] != '{')
                        return failure(Status::InvalidShape, cursor);
                    continue;
                }
                if (cursor >= source.size() || source[cursor] != ']')
                    return failure(Status::InvalidSyntax, cursor);
                ++cursor;
                break;
            }
        } else {
            MetadataTemplateResult parsed
                = json_parse_record(source, cursor, &selected, nullptr,
                                    seen.get());
            if (!parsed.ok())
                return parsed;
            cursor  = selected.end;
            records = 1U;
            matches = source_file.empty() ? 1U
                      : selected.has_selector
                              && json_string_equals_view(
                                  source, selected.selector_token, source_file)
                          ? 1U
                          : 0U;
        }
        json_skip_space(source, &cursor);
        if (cursor != source.size())
            return failure(Status::InvalidSyntax, cursor);
        if (source_file.empty() && records != 1U)
            return failure(Status::AmbiguousSelection, 0U);
        if (matches == 0U)
            return failure(Status::SelectionNotFound, 0U);
        if (matches != 1U)
            return failure(Status::AmbiguousSelection, 0U);

        *assignment_count = selected.field_count;
        if (selected.text_size != 0U) {
            text_storage->reset(new (std::nothrow) char[selected.text_size]);
            if (!*text_storage)
                return failure(Status::AllocationFailed, selected.start);
        }
        if (selected.field_count != 0U) {
            assignments_storage->reset(
                new (std::nothrow) MetadataAssignment[selected.field_count]);
            if (!*assignments_storage)
                return failure(Status::AllocationFailed, selected.start);
        }
        OutputBuilder output { { text_storage->get(), selected.text_size },
                               { assignments_storage->get(),
                                 selected.field_count } };
        JsonRecordInfo written {};
        MetadataTemplateResult parsed
            = json_parse_record(source, selected.start, &written, &output,
                                seen.get());
        if (!parsed.ok())
            return parsed;
        if (!output.assignments.empty() || !output.text.empty())
            return failure(Status::InvalidSyntax, selected.start);
        return {};
    }

    enum class CsvDelimiter : uint8_t { Comma, Newline, End };

    struct CsvField final {
        std::size_t start        = 0U;
        std::size_t end          = 0U;
        std::size_t decoded_size = 0U;
        bool quoted              = false;
    };

    MetadataTemplateResult csv_delimiter(std::string_view source,
                                         std::size_t cursor,
                                         CsvDelimiter* delimiter,
                                         std::size_t* next) noexcept
    {
        if (cursor == source.size()) {
            *delimiter = CsvDelimiter::End;
            *next      = cursor;
            return {};
        }
        if (source[cursor] == ',') {
            *delimiter = CsvDelimiter::Comma;
            *next      = cursor + 1U;
            return {};
        }
        if (source[cursor] == '\n') {
            *delimiter = CsvDelimiter::Newline;
            *next      = cursor + 1U;
            return {};
        }
        if (source[cursor] == '\r') {
            if (cursor + 1U >= source.size() || source[cursor + 1U] != '\n')
                return failure(Status::InvalidSyntax, cursor);
            *delimiter = CsvDelimiter::Newline;
            *next      = cursor + 2U;
            return {};
        }
        return failure(Status::InvalidSyntax, cursor);
    }

    MetadataTemplateResult csv_parse_field(std::string_view source,
                                           std::size_t start, CsvField* field,
                                           CsvDelimiter* delimiter,
                                           std::size_t* next) noexcept
    {
        if (start > source.size())
            return failure(Status::InvalidSyntax, source.size());
        std::size_t cursor  = start;
        field->quoted       = cursor < source.size() && source[cursor] == '"';
        field->decoded_size = 0U;
        if (field->quoted) {
            field->start = cursor + 1U;
            cursor       = field->start;
            while (cursor < source.size()) {
                if (source[cursor] == '"') {
                    if (cursor + 1U < source.size()
                        && source[cursor + 1U] == '"') {
                        ++field->decoded_size;
                        cursor += 2U;
                        continue;
                    }
                    field->end = cursor;
                    ++cursor;
                    return csv_delimiter(source, cursor, delimiter, next);
                }
                std::size_t after  = 0U;
                uint32_t codepoint = 0U;
                if (!utf8_next(source, cursor, &after, &codepoint))
                    return failure(Status::InvalidUtf8, cursor);
                if (codepoint == 0U)
                    return failure(Status::InvalidSyntax, cursor);
                field->decoded_size += after - cursor;
                cursor = after;
            }
            return failure(Status::InvalidSyntax, source.size());
        }

        field->start = cursor;
        while (cursor < source.size()) {
            if (source[cursor] == ',' || source[cursor] == '\n'
                || source[cursor] == '\r')
                break;
            if (source[cursor] == '"')
                return failure(Status::InvalidSyntax, cursor);
            std::size_t after  = 0U;
            uint32_t codepoint = 0U;
            if (!utf8_next(source, cursor, &after, &codepoint))
                return failure(Status::InvalidUtf8, cursor);
            if (codepoint == 0U)
                return failure(Status::InvalidSyntax, cursor);
            cursor = after;
        }
        field->end          = cursor;
        field->decoded_size = field->end - field->start;
        return csv_delimiter(source, cursor, delimiter, next);
    }

    MetadataTemplateResult csv_parse_row(std::string_view source,
                                         std::size_t start, CsvField* fields,
                                         std::size_t capacity,
                                         std::size_t* field_count,
                                         std::size_t* next) noexcept
    {
        std::size_t cursor = start;
        std::size_t count  = 0U;
        while (true) {
            if (count >= capacity)
                return failure(Status::LimitExceeded, cursor);
            CsvDelimiter delimiter        = CsvDelimiter::End;
            std::size_t after             = cursor;
            MetadataTemplateResult parsed = csv_parse_field(source, cursor,
                                                            &fields[count],
                                                            &delimiter, &after);
            if (!parsed.ok())
                return parsed;
            ++count;
            if (delimiter == CsvDelimiter::Comma) {
                cursor = after;
                continue;
            }
            *field_count = count;
            *next        = after;
            return {};
        }
    }

    bool csv_next_byte(std::string_view source, const CsvField& field,
                       std::size_t* cursor, char* value) noexcept
    {
        if (*cursor >= field.end)
            return false;
        *value = source[*cursor];
        ++*cursor;
        if (field.quoted && *value == '"' && *cursor < field.end
            && source[*cursor] == '"')
            ++*cursor;
        return true;
    }

    bool csv_field_equals_view(std::string_view source, const CsvField& field,
                               std::string_view value) noexcept
    {
        if (field.decoded_size != value.size())
            return false;
        std::size_t cursor = field.start;
        std::size_t offset = 0U;
        char byte          = '\0';
        while (csv_next_byte(source, field, &cursor, &byte)) {
            if (byte != value[offset++])
                return false;
        }
        return offset == value.size();
    }

    bool csv_fields_equal(std::string_view source, const CsvField& left,
                          const CsvField& right) noexcept
    {
        if (left.decoded_size != right.decoded_size)
            return false;
        std::size_t a = left.start;
        std::size_t b = right.start;
        char ca       = '\0';
        char cb       = '\0';
        while (csv_next_byte(source, left, &a, &ca)) {
            if (!csv_next_byte(source, right, &b, &cb) || ca != cb)
                return false;
        }
        return !csv_next_byte(source, right, &b, &cb);
    }

    std::size_t csv_decode(std::string_view source, const CsvField& field,
                           char* output) noexcept
    {
        std::size_t cursor  = field.start;
        std::size_t written = 0U;
        char byte           = '\0';
        while (csv_next_byte(source, field, &cursor, &byte))
            output[written++] = byte;
        return written;
    }

    MetadataTemplateResult
    add_csv_assignment(std::string_view source, const CsvField& name,
                       const CsvField& value, uint32_t* count,
                       std::size_t* text_size, OutputBuilder* output,
                       std::size_t error_offset) noexcept
    {
        const auto result = account_assignment(name.decoded_size,
                                               value.decoded_size, count,
                                               text_size, output, error_offset);
        if (!result.ok() || !output)
            return result;
        char* const target = output->text.data();
        csv_decode(source, name, target);
        csv_decode(source, value, target + name.decoded_size);
        output->commit(name.decoded_size, value.decoded_size);
        return {};
    }

    struct CsvRecordInfo final {
        std::size_t row_start   = 0U;
        std::size_t field_count = 0U;
        std::size_t text_size   = 0U;
    };

    MetadataTemplateResult parse_csv_content(
        std::string_view source, std::string_view source_file,
        std::unique_ptr<char[]>* text_storage,
        std::unique_ptr<MetadataAssignment[]>* assignments_storage,
        std::size_t* assignment_count) noexcept
    {
        if (source.empty())
            return failure(Status::InvalidSyntax, 0U);
        // A field separator consumes at least one byte. Keep the two
        // bounded rows off the stack, also for the maximum-width input.
        const std::size_t capacity
            = std::min<std::size_t>(source.size() + 1U,
                                    kMetadataTemplateMaxFields + 1U);
        std::unique_ptr<CsvField[]> scratch(new (std::nothrow)
                                                CsvField[2U * capacity]);
        if (!scratch)
            return failure(Status::AllocationFailed, 0U);
        std::span<CsvField> headers { scratch.get(), capacity };
        std::span<CsvField> row { scratch.get() + capacity, capacity };
        std::size_t header_count = 0U;
        std::size_t cursor       = 0U;
        MetadataTemplateResult parsed
            = csv_parse_row(source, cursor, headers.data(), headers.size(),
                            &header_count, &cursor);
        if (!parsed.ok())
            return parsed;
        const std::size_t rows_start = cursor;
        const bool pairs             = header_count == 2U
                           && csv_field_equals_view(source, headers[0], "name")
                           && csv_field_equals_view(source, headers[1],
                                                    "value");

        std::size_t total_fields  = 0U;
        std::size_t total_text    = 0U;
        std::size_t selected_rows = 0U;
        CsvRecordInfo selected {};
        std::size_t record_count  = 0U;
        std::size_t source_column = headers.size();

        if (pairs) {
            uint32_t pair_fields = 0U;
            while (cursor < source.size()) {
                const std::size_t row_start = cursor;
                std::size_t count           = 0U;
                parsed = csv_parse_row(source, cursor, row.data(), row.size(),
                                       &count, &cursor);
                if (!parsed.ok())
                    return parsed;
                if (count != 2U)
                    return failure(Status::InvalidShape, row_start,
                                   pair_fields);
                parsed = add_csv_assignment(source, row[0], row[1],
                                            &pair_fields, &total_text, nullptr,
                                            row_start);
                if (!parsed.ok())
                    return parsed;
                ++record_count;
            }
            if (record_count == 0U)
                return failure(Status::InvalidShape, source.size());
            if (!source_file.empty())
                return failure(Status::SelectionNotFound, 0U);
            total_fields         = pair_fields;
            selected.field_count = total_fields;
            selected.text_size   = total_text;
        } else {
            for (std::size_t i = 0U; i < header_count; ++i) {
                const CsvField& header = headers[i];
                if (header.decoded_size == 0U)
                    return failure(Status::InvalidShape, header.start);
                if (header.decoded_size > kMetadataNamedMaxNameBytes)
                    return failure(Status::LimitExceeded, header.start);
                for (std::size_t previous = 0U; previous < i; ++previous) {
                    if (csv_fields_equal(source, header, headers[previous]))
                        return failure(Status::DuplicateKey, header.start);
                }
                if (csv_field_equals_view(source, header, "SourceFile"))
                    source_column = i;
            }
            while (cursor < source.size()) {
                const std::size_t row_start = cursor;
                std::size_t count           = 0U;
                parsed = csv_parse_row(source, cursor, row.data(), row.size(),
                                       &count, &cursor);
                if (!parsed.ok())
                    return parsed;
                if (count != header_count)
                    return failure(Status::InvalidShape, row_start);

                std::size_t row_fields = 0U;
                std::size_t row_text   = 0U;
                for (std::size_t i = 0U; i < header_count; ++i) {
                    if (i == source_column || row[i].decoded_size == 0U)
                        continue;
                    if (row[i].decoded_size > kMetadataTemplateMaxValueBytes)
                        return failure(Status::LimitExceeded, row[i].start,
                                       static_cast<uint32_t>(row_fields));
                    if (row_fields >= kMetadataTemplateMaxFields)
                        return failure(Status::LimitExceeded, row[i].start,
                                       static_cast<uint32_t>(row_fields));
                    const std::size_t addition = headers[i].decoded_size
                                                 + row[i].decoded_size;
                    if (addition
                        > kMetadataTemplateMaxTotalTextBytes - row_text)
                        return failure(Status::LimitExceeded, row[i].start,
                                       static_cast<uint32_t>(row_fields));
                    row_text += addition;
                    ++row_fields;
                }
                if (row_fields == 0U)
                    return failure(Status::InvalidShape, row_start);

                const bool matches_source
                    = source_file.empty()
                          ? record_count == 0U
                          : source_column < header_count
                                && csv_field_equals_view(source,
                                                         row[source_column],
                                                         source_file);
                if (matches_source) {
                    ++selected_rows;
                    if (selected_rows == 1U) {
                        selected.row_start   = row_start;
                        selected.field_count = row_fields;
                        selected.text_size   = row_text;
                    }
                }
                ++record_count;
            }
            if (record_count == 0U)
                return failure(Status::InvalidShape, source.size());
            if (source_file.empty() && record_count != 1U)
                return failure(Status::AmbiguousSelection, 0U);
            if (selected_rows == 0U)
                return failure(Status::SelectionNotFound, 0U);
            if (selected_rows != 1U)
                return failure(Status::AmbiguousSelection, 0U);
            total_fields = selected.field_count;
            total_text   = selected.text_size;
        }

        if (total_fields == 0U)
            return failure(Status::InvalidShape, selected.row_start);
        *assignment_count = total_fields;
        if (total_text != 0U) {
            text_storage->reset(new (std::nothrow) char[total_text]);
            if (!*text_storage)
                return failure(Status::AllocationFailed, selected.row_start);
        }
        assignments_storage->reset(new (std::nothrow)
                                       MetadataAssignment[total_fields]);
        if (!*assignments_storage)
            return failure(Status::AllocationFailed, selected.row_start);
        OutputBuilder output { { text_storage->get(), total_text },
                               { assignments_storage->get(), total_fields } };
        uint32_t written_fields  = 0U;
        std::size_t written_text = 0U;
        if (pairs) {
            cursor = rows_start;
            while (cursor < source.size()) {
                std::size_t count = 0U;
                parsed = csv_parse_row(source, cursor, row.data(), row.size(),
                                       &count, &cursor);
                if (!parsed.ok())
                    return parsed;
                if (count != 2U)
                    return failure(Status::InvalidShape, cursor,
                                   written_fields);
                parsed = add_csv_assignment(source, row[0], row[1],
                                            &written_fields, &written_text,
                                            &output, cursor);
                if (!parsed.ok())
                    return parsed;
            }
        } else {
            std::size_t count = 0U;
            parsed = csv_parse_row(source, selected.row_start, row.data(),
                                   row.size(), &count, &cursor);
            if (!parsed.ok())
                return parsed;
            if (count != header_count)
                return failure(Status::InvalidShape, selected.row_start);
            for (std::size_t i = 0U; i < header_count; ++i) {
                if (i == source_column || row[i].decoded_size == 0U)
                    continue;
                parsed = add_csv_assignment(source, headers[i], row[i],
                                            &written_fields, &written_text,
                                            &output, row[i].start);
                if (!parsed.ok())
                    return parsed;
            }
        }
        if (!output.assignments.empty() || !output.text.empty())
            return failure(Status::InvalidSyntax, 0U);
        return {};
    }

}  // namespace

std::span<const MetadataAssignment>
MetadataTemplate::assignments() const& noexcept
{
    return { assignments_.get(), assignment_count_ };
}

MetadataTemplate::MetadataTemplate(MetadataTemplate&& other) noexcept
    : text_(std::move(other.text_))
    , assignments_(std::move(other.assignments_))
    , assignment_count_(other.assignment_count_)
{
    other.assignment_count_ = 0U;
}

MetadataTemplate&
MetadataTemplate::operator=(MetadataTemplate&& other) noexcept
{
    if (this != &other) {
        text_                   = std::move(other.text_);
        assignments_            = std::move(other.assignments_);
        assignment_count_       = other.assignment_count_;
        other.assignment_count_ = 0U;
    }
    return *this;
}

const char*
metadata_template_status_name(MetadataTemplateStatus status) noexcept
{
    switch (status) {
    case MetadataTemplateStatus::Ok: return "ok";
    case MetadataTemplateStatus::NullOutput: return "null_output";
    case MetadataTemplateStatus::InvalidFormat: return "invalid_format";
    case MetadataTemplateStatus::InvalidSyntax: return "invalid_syntax";
    case MetadataTemplateStatus::InvalidUtf8: return "invalid_utf8";
    case MetadataTemplateStatus::InvalidShape: return "invalid_shape";
    case MetadataTemplateStatus::DuplicateKey: return "duplicate_key";
    case MetadataTemplateStatus::SelectionNotFound:
        return "selection_not_found";
    case MetadataTemplateStatus::AmbiguousSelection:
        return "ambiguous_selection";
    case MetadataTemplateStatus::LimitExceeded: return "limit_exceeded";
    case MetadataTemplateStatus::AllocationFailed: return "allocation_failed";
    }
    return "invalid_status";
}

MetadataTemplateResult
parse_metadata_template(std::string_view source, MetadataTemplateFormat format,
                        MetadataTemplate* output,
                        std::string_view source_file) noexcept
{
    if (output == nullptr)
        return failure(Status::NullOutput, 0U);
    if (format != MetadataTemplateFormat::Json
        && format != MetadataTemplateFormat::Csv)
        return failure(Status::InvalidFormat, 0U);
    if (source.size() > kMetadataTemplateMaxInputBytes)
        return failure(Status::LimitExceeded, kMetadataTemplateMaxInputBytes);

    constexpr std::string_view bom = "\xef\xbb\xbf";
    const std::size_t prefix       = source.starts_with(bom) ? bom.size() : 0U;
    source.remove_prefix(prefix);
    MetadataTemplate candidate;
    const auto parse              = format == MetadataTemplateFormat::Json
                                        ? parse_json_content
                                        : parse_csv_content;
    MetadataTemplateResult result = parse(source, source_file, &candidate.text_,
                                          &candidate.assignments_,
                                          &candidate.assignment_count_);
    if (!result.ok()) {
        result.offset += prefix;
        return result;
    }
    *output = std::move(candidate);
    return {};
}

}  // namespace openmeta
